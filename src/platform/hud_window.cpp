#include "platform/hud_window.hpp"

#include "core/languages.hpp"
#include "core/text.hpp"
#include "platform/instance.hpp"
#include "platform/screen_bounds.hpp"
#include "strata/frame.hpp"
#include "ui/fonts.hpp"
#include "ui/painter.hpp"
#include "ui/theme.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace vrctt::platform {

namespace {

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

HWND as_hwnd(void* h) noexcept { return static_cast<HWND>(h); }

} // namespace

HudWindow::~HudWindow()
{
    destroy();
}

bool HudWindow::create(const std::shared_ptr<Gpu::SharedDevice>& shared_gpu, const ui::Theme& theme,
                       int x, int y, int w, int h, float opacity, bool click_through)
{
    if (hwnd_ != nullptr) { return true; }

    const HINSTANCE inst = ::GetModuleHandleW(nullptr);
    WNDCLASSEXW     wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = reinterpret_cast<WNDPROC>(&HudWindow::proc);
    wc.hInstance     = inst;
    wc.hCursor       = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = instance::k_hud_window_class;
    ::RegisterClassExW(&wc);

    DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE;
    if (click_through) { ex |= WS_EX_TRANSPARENT; }
    constexpr DWORD style = WS_POPUP | WS_THICKFRAME;

    const int init_w = std::max(260, w);
    const int init_h = std::max(120, h);
    const auto mons  = enumerate_monitor_rects();
    const ScreenRect safe = clamp_rect_to_monitors({x, y, x + init_w, y + init_h}, mons, false);

    hwnd_ = ::CreateWindowExW(ex, instance::k_hud_window_class, L"VRC-RTT HUD", style,
                              safe.left, safe.top, safe.width(), safe.height(), nullptr, nullptr, inst, this);
    if (hwnd_ == nullptr) { return false; }

    platform_.attach(hwnd_);

    const int round = 2;
    ::DwmSetWindowAttribute(as_hwnd(hwnd_), DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof(round));
    const BOOL dark = theme.dark() ? TRUE : FALSE;
    ::DwmSetWindowAttribute(as_hwnd(hwnd_), DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    ::SetWindowPos(as_hwnd(hwnd_), nullptr, 0, 0, 0, 0,
                   SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    opacity_       = std::clamp(opacity, 0.25f, 1.0f);
    click_through_ = click_through;
    ::SetLayeredWindowAttributes(as_hwnd(hwnd_), 0, static_cast<BYTE>(std::lround(opacity_ * 255.0f)), LWA_ALPHA);

    auto created = ui::create_context(theme.style(), platform_.dpi_scale());
    if (!created) {
        destroy();
        return false;
    }
    if (!gpu_.use_shared_device(shared_gpu)) {
        if (!gpu_.create_device()) {
            destroy();
            return false;
        }
    }
    if (!gpu_.create_swap_chain(hwnd_, false)) {
        destroy();
        return false;
    }
    ui_.emplace(std::move(*created));
    if (!gpu_.create_renderer(*ui_)) {
        destroy();
        return false;
    }
    return true;
}

void HudWindow::destroy()
{
    ui_.reset();
    if (hwnd_ != nullptr) {
        ::DestroyWindow(as_hwnd(hwnd_));
        hwnd_ = nullptr;
    }
    visible_ = false;
}

void HudWindow::set_visible(bool show)
{
    if (hwnd_ == nullptr) { return; }
    visible_ = show;
    if (show) {
        ensure_on_screen();
    }
    ::ShowWindow(as_hwnd(hwnd_), show ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (show && ui_) { ui_->invalidate(); }
}

void HudWindow::ensure_on_screen()
{
    if (hwnd_ == nullptr) { return; }
    RECT wr{};
    if (!::GetWindowRect(as_hwnd(hwnd_), &wr)) { return; }
    const ScreenRect cur{wr.left, wr.top, wr.right, wr.bottom};
    const auto       mons = enumerate_monitor_rects();
    const ScreenRect safe = clamp_rect_to_monitors(cur, mons, false);
    if (safe.left != cur.left || safe.top != cur.top || safe.right != cur.right || safe.bottom != cur.bottom) {
        ::SetWindowPos(as_hwnd(hwnd_), nullptr, safe.left, safe.top, safe.width(), safe.height(),
                       SWP_NOZORDER | SWP_NOACTIVATE);
        if (on_bounds_changed) { on_bounds_changed(); }
    }
}

void HudWindow::set_opacity(float opacity)
{
    opacity_ = std::clamp(opacity, 0.25f, 1.0f);
    if (hwnd_ != nullptr) {
        ::SetLayeredWindowAttributes(as_hwnd(hwnd_), 0, static_cast<BYTE>(std::lround(opacity_ * 255.0f)), LWA_ALPHA);
    }
}

void HudWindow::set_click_through(bool on)
{
    click_through_ = on;
    if (hwnd_ != nullptr) {
        LONG_PTR ex = ::GetWindowLongPtrW(as_hwnd(hwnd_), GWL_EXSTYLE);
        if (on) { ex |= WS_EX_TRANSPARENT; }
        else { ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT); }
        ::SetWindowLongPtrW(as_hwnd(hwnd_), GWL_EXSTYLE, ex);
    }
}

void HudWindow::set_auto_scroll(bool on)
{
    auto_scroll_ = on;
    if (on) {
        hud_settle_frames_ = 3;
        if (ui_) { ui_->invalidate(); }
    }
}

void HudWindow::set_font_delta(int delta)
{
    font_delta_ = std::clamp(delta, -1, 1);
    if (ui_) { ui_->invalidate(); }
}

void HudWindow::sync_theme(const ui::Theme& theme)
{
    if (!ui_) { return; }
    ui_->theme() = theme.style();
    if (hwnd_ != nullptr) {
        const BOOL dark = theme.dark() ? TRUE : FALSE;
        ::DwmSetWindowAttribute(as_hwnd(hwnd_), DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    }
    ui_->invalidate();
}

void HudWindow::get_bounds(int& x, int& y, int& w, int& h) const
{
    if (hwnd_ == nullptr) { return; }
    RECT r{};
    if (::GetWindowRect(as_hwnd(hwnd_), &r)) {
        x = r.left;
        y = r.top;
        w = r.right - r.left;
        h = r.bottom - r.top;
    }
}

bool HudWindow::step(const pipeline::PipelineSnapshot& snap, const ui::Theme& theme, bool force_draw)
{
    if (!visible_ || !ui_ || hwnd_ == nullptr) { return true; }
    if (close_requested_) {
        close_requested_ = false;
        set_visible(false);
        return false;
    }

    if (std::exchange(resized_, false)) {
        gpu_.resize();
        ui_->invalidate();
    }

    const auto& pal = theme.pal();
    const ui::FontSet fonts{};
    strata::input_state in = platform_.new_frame();
    ui_->begin_frame(in);

    const strata::vec2 ds    = ui_->display_size();
    const float        bar_h = 26.0f;

    // 1. Static non-scrolling header panel (never scrolls; X button can never collide with feed scrollbar)
    ui_->push_var(strata::style_var::padding, 0.0f);
    ui_->push_var(strata::style_var::item_spacing, 0.0f);
    if (ui_->begin_window("##hud_bar", {0.0f, 0.0f}, {ds.x, bar_h},
                          strata::window_flags::placed | strata::window_flags::no_title_bar |
                              strata::window_flags::no_background | strata::window_flags::no_collapse)) {
        auto& dl = ui_->draw();
        drag_bar_rect_ = {{0.0f, 0.0f}, {ds.x, bar_h}};
        dl.rect_filled(drag_bar_rect_, pal.title_bar);
        dl.rect_filled({{0.0f, bar_h - 1.0f}, {ds.x, bar_h}}, pal.divider);

        const strata::color dot_col = snap.vrchat_muted ? pal.warning : (snap.mic_speaking ? pal.success : pal.accent);
        dl.circle_filled({12.0f, bar_h * 0.5f}, 3.5f, dot_col);
        {
            ui::Painter p{*ui_, theme, fonts};
            const char* st = snap.vrchat_muted ? "VRC Muted" : (snap.mic_speaking ? "Speaking" : (click_through_ ? "Locked HUD" : "Live HUD"));
            const float right_reserve = click_through_ ? 12.0f : 144.0f;
            p.text_left({{22.0f, 0.0f}, {std::max(30.0f, ds.x - right_reserve), bar_h}}, st, pal.text_dim, fonts.caption);

            if (!click_through_) {
                close_rect_ = {{ds.x - 26.0f, 2.0f}, {ds.x - 2.0f, bar_h - 2.0f}};
                lock_rect_  = {{close_rect_.min.x - 26.0f, 3.0f}, {close_rect_.min.x - 4.0f, bar_h - 3.0f}};
                font_rect_  = {{lock_rect_.min.x - 32.0f, 3.0f}, {lock_rect_.min.x - 4.0f, bar_h - 3.0f}};
                auto_rect_  = {{font_rect_.min.x - 46.0f, 3.0f}, {font_rect_.min.x - 4.0f, bar_h - 3.0f}};

                const bool auto_hov = auto_rect_.contains(ui_->mouse_pos());
                const strata::color auto_bg = auto_scroll_
                    ? pal.accent_soft
                    : (auto_hov ? pal.hover : pal.card);
                dl.rect_filled(auto_rect_, auto_bg, 4.0f);
                dl.rect_outline(auto_rect_, auto_scroll_ ? pal.accent.scaled_alpha(0.55f) : pal.border, 4.0f, 1.0f);
                p.text_center(auto_rect_, "Auto", auto_scroll_ ? pal.accent_hover : pal.text_dim, fonts.caption);
                if (auto_hov && ui_->mouse_clicked(strata::mouse_button::left)) {
                    auto_scroll_ = !auto_scroll_;
                    if (auto_scroll_) { hud_settle_frames_ = 3; }
                    if (on_auto_scroll_changed) { on_auto_scroll_changed(auto_scroll_); }
                }

                const bool font_hov = font_rect_.contains(ui_->mouse_pos());
                dl.rect_filled(font_rect_, font_hov ? pal.hover : pal.card, 4.0f);
                dl.rect_outline(font_rect_, pal.border, 4.0f, 1.0f);
                const char* flbl = (font_delta_ < 0) ? "A-" : (font_delta_ > 0 ? "A+" : "Aa");
                p.text_center(font_rect_, flbl, font_hov ? pal.text : pal.text_dim, fonts.caption);
                if (font_hov && ui_->mouse_clicked(strata::mouse_button::left)) {
                    font_delta_ = (font_delta_ >= 1) ? -1 : (font_delta_ + 1);
                    if (on_font_delta_changed) { on_font_delta_changed(font_delta_); }
                    ui_->invalidate();
                }

                const bool lock_hov = lock_rect_.contains(ui_->mouse_pos());
                dl.rect_filled(lock_rect_, lock_hov ? pal.hover : pal.card, 4.0f);
                dl.rect_outline(lock_rect_, pal.border, 4.0f, 1.0f);
                p.glyph_center(lock_rect_, ui::glyph::lock, lock_hov ? pal.accent_hover : pal.text_dim, fonts.tile);
                if (lock_hov && ui_->mouse_clicked(strata::mouse_button::left)) {
                    set_click_through(true);
                    if (on_click_through_changed) { on_click_through_changed(true); }
                }

                const bool hov = close_rect_.contains(ui_->mouse_pos());
                if (hov) {
                    dl.rect_filled(close_rect_, pal.close_hover, 4.0f);
                    if (ui_->mouse_clicked(strata::mouse_button::left)) { close_requested_ = true; }
                }
                p.glyph_center(close_rect_, ui::glyph::close, hov ? strata::color{255, 255, 255, 255} : pal.text_dim, fonts.tile);
            } else {
                font_rect_  = {};
                lock_rect_  = {};
                auto_rect_  = {};
                close_rect_ = {};
            }
        }
    }
    ui_->end_window();
    ui_->pop_var(2);

    // 2. Strictly clipped scrollable conversation feed below header bar
    const float feed_h = std::max(24.0f, ds.y - bar_h);
    ui_->push_var(strata::style_var::padding, 8.0f);
    ui_->push_var(strata::style_var::item_spacing, 4.0f);
    if (ui_->begin_window("##hud_feed", {0.0f, bar_h}, {ds.x, feed_h},
                          strata::window_flags::placed | strata::window_flags::no_title_bar |
                              strata::window_flags::no_background | strata::window_flags::no_collapse)) {
        ui_->draw().rect_filled({{0.0f, bar_h}, ds}, pal.window);

        std::size_t sig = snap.items.size() * 1315423911u;
        sig ^= snap.live_mic_partial.size() * 2654435761u;
        sig ^= snap.live_peer_partial.size() * 97531u;
        if (!snap.items.empty()) {
            sig ^= snap.items.back().id * 31u + snap.items.back().translated_text.size() * 17u;
        }
        if (sig != hud_last_sig_) {
            hud_last_sig_ = sig;
            if (auto_scroll_ || click_through_) { hud_settle_frames_ = 3; }
        }

        const auto&       my_l     = core::find_language(snap.my_language);
        const auto&       tg_l     = core::find_language(snap.target_language);
        const std::size_t max_show = 24;
        const std::size_t start    = snap.items.size() > max_show ? snap.items.size() - max_show : 0;
        if (snap.items.empty() && snap.live_peer_partial.empty() && snap.live_mic_partial.empty()) {
            ui_->text_dim(std::format("Waiting for {} or {} speech...", my_l.name, tg_l.name));
        } else {
            const strata::font_id primary_f   = (font_delta_ > 0) ? fonts.large : ((font_delta_ < 0) ? fonts.body : fonts.bold);
            const strata::font_id secondary_f = (font_delta_ > 0) ? fonts.body : fonts.caption;
            for (std::size_t i = start; i < snap.items.size(); ++i) {
                const auto& it   = snap.items[i];
                const bool  mine = (it.dir == core::UtteranceDirection::outgoing);
                ui_->push_id(it.id);
                {
                    auto f = ui_->with_font(primary_f);
                    ui_->text_wrapped_colored(mine ? pal.accent_hover : pal.text,
                                              std::format("{} {}", mine ? "You:" : "VRC:", it.translated_text));
                }
                {
                    auto f = ui_->with_font(secondary_f);
                    ui_->text_wrapped_colored(pal.text_dim, it.source_text);
                }
                if (i + 1 < snap.items.size() || !snap.live_peer_partial.empty() || !snap.live_mic_partial.empty()) {
                    ui_->separator();
                }
                ui_->pop_id();
            }

            // Live partials appear at the bottom right where the user is looking
            if (!snap.live_peer_partial.empty()) {
                auto f = ui_->with_font(fonts.caption);
                ui_->text_wrapped_colored(pal.peer_accent, std::format("[{}...] {}", tg_l.short_code, snap.live_peer_partial));
            }
            if (!snap.live_mic_partial.empty()) {
                auto f = ui_->with_font(fonts.caption);
                ui_->text_wrapped_colored(pal.accent_hover, std::format("[{}...] {}", my_l.short_code, snap.live_mic_partial));
            }
        }

        if (auto_scroll_ || click_through_) {
            ui_->set_scroll_y(1.0e9f);
            if (hud_settle_frames_ > 0) {
                --hud_settle_frames_;
                ui_->invalidate();
            }
        }
    }
    ui_->end_window();
    ui_->pop_var(2);

    // Crisp outer frame drawn on foreground layer
    {
        auto fg = ui_->layer(strata::layer::foreground);
        ui_->draw().rect_outline({{0.5f, 0.5f}, {ds.x - 0.5f, ds.y - 0.5f}}, pal.border, 0.0f, 1.0f);
    }
    strata::end_frame(*ui_, platform_);

    const bool atlas_grew = ui_->font().resized();
    if (ui_->font().dirty()) {
        (void)strata::sync_font_atlas(*ui_, gpu_.renderer());
        if (atlas_grew) { ui_->invalidate(); }
    }

    if (!atlas_grew && (force_draw || !ui_->frame_unchanged())) {
        (void)gpu_.present(*ui_, pal.window);
    }
    return true;
}

std::intptr_t __stdcall HudWindow::proc(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam)
{
    HWND  h    = as_hwnd(hwnd);
    auto* self = reinterpret_cast<HudWindow*>(::GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self == nullptr) {
        if (msg == WM_NCCREATE) {
            self = static_cast<HudWindow*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            ::SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return ::DefWindowProcW(h, msg, wparam, lparam);
    }
    return self->handle_message(hwnd, msg, wparam, lparam);
}

std::intptr_t HudWindow::handle_message(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam)
{
    HWND h = as_hwnd(hwnd);
    (void)platform_.handle_message(hwnd, msg, wparam, lparam);
    if (strata::win32_platform::swallows(msg)) { return 0; }

    switch (msg) {
    case WM_NCCALCSIZE:
        if (wparam != 0) { return 0; }
        break;
    case WM_NCHITTEST: {
        if (click_through_) { return HTTRANSPARENT; }
        RECT wr{};
        ::GetWindowRect(h, &wr);
        const int   x = GET_X_LPARAM(lparam) - wr.left;
        const int   y = GET_Y_LPARAM(lparam) - wr.top;
        const int   w = wr.right - wr.left;
        const int   ht = wr.bottom - wr.top;
        const float s  = platform_.dpi_scale();
        const int   b  = std::max(5, static_cast<int>(std::lround(6.0f * s)));
        const bool  l  = x < b;
        const bool  r  = x >= w - b;
        const bool  t  = y < b;
        const bool  d  = y >= ht - b;
        if (t && l) { return HTTOPLEFT; }
        if (t && r) { return HTTOPRIGHT; }
        if (d && l) { return HTBOTTOMLEFT; }
        if (d && r) { return HTBOTTOMRIGHT; }
        if (l) { return HTLEFT; }
        if (r) { return HTRIGHT; }
        if (t) { return HTTOP; }
        if (d) { return HTBOTTOM; }

        const strata::vec2 lp{static_cast<float>(x) / s, static_cast<float>(y) / s};
        if (close_rect_.contains(lp) || lock_rect_.contains(lp) || font_rect_.contains(lp) || auto_rect_.contains(lp)) {
            return HTCLIENT;
        }
        if (drag_bar_rect_.contains(lp)) { return HTCAPTION; }
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        auto*       mm    = reinterpret_cast<MINMAXINFO*>(lparam);
        const float scale = platform_.dpi_scale() > 0.0f ? platform_.dpi_scale() : 1.0f;
        mm->ptMinTrackSize.x = static_cast<LONG>(std::lround(260.0f * scale));
        mm->ptMinTrackSize.y = static_cast<LONG>(std::lround(120.0f * scale));
        return 0;
    }
    case WM_MOVING: {
        auto*            rc   = reinterpret_cast<RECT*>(lparam);
        const auto       mons = enumerate_monitor_rects();
        const ScreenRect safe = clamp_rect_to_monitors({rc->left, rc->top, rc->right, rc->bottom}, mons, true);
        rc->left              = safe.left;
        rc->top               = safe.top;
        rc->right             = safe.right;
        rc->bottom            = safe.bottom;
        return TRUE;
    }
    case WM_SIZING: {
        auto*            rc    = reinterpret_cast<RECT*>(lparam);
        const float      scale = platform_.dpi_scale() > 0.0f ? platform_.dpi_scale() : 1.0f;
        const int        min_w = std::max(260, static_cast<int>(std::lround(260.0f * scale)));
        const int        min_h = std::max(120, static_cast<int>(std::lround(120.0f * scale)));
        const auto       mons  = enumerate_monitor_rects();
        const ScreenRect safe  = clamp_sizing_rect_to_monitors({rc->left, rc->top, rc->right, rc->bottom},
                                                               static_cast<int>(wparam), min_w, min_h, mons);
        rc->left               = safe.left;
        rc->top                = safe.top;
        rc->right              = safe.right;
        rc->bottom             = safe.bottom;
        return TRUE;
    }
    case WM_WINDOWPOSCHANGING: {
        auto* wp = reinterpret_cast<WINDOWPOS*>(lparam);
        if ((wp->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
            RECT cur{};
            if (::GetWindowRect(h, &cur)) {
                const int x = (wp->flags & SWP_NOMOVE) ? cur.left : wp->x;
                const int y = (wp->flags & SWP_NOMOVE) ? cur.top : wp->y;
                const int w = (wp->flags & SWP_NOSIZE) ? (cur.right - cur.left) : wp->cx;
                const int ht = (wp->flags & SWP_NOSIZE) ? (cur.bottom - cur.top) : wp->cy;
                if (w > 0 && ht > 0) {
                    const auto       mons = enumerate_monitor_rects();
                    const ScreenRect prop{x, y, x + w, y + ht};
                    if (!is_rect_fully_on_monitors(prop, mons)) {
                        const ScreenRect safe = clamp_rect_to_monitors(prop, mons, true);
                        if (!(wp->flags & SWP_NOMOVE)) {
                            wp->x = safe.left;
                            wp->y = safe.top;
                        }
                        if (!(wp->flags & SWP_NOSIZE)) {
                            wp->cx = safe.width();
                            wp->cy = safe.height();
                        }
                    }
                }
            }
        }
        return 0;
    }
    case WM_EXITSIZEMOVE:
        ensure_on_screen();
        if (on_bounds_changed) { on_bounds_changed(); }
        return 0;
    case WM_DISPLAYCHANGE:
        ensure_on_screen();
        return 0;
    case WM_DPICHANGED: {
        const float next_dpi = static_cast<float>(HIWORD(wparam)) / 96.0f;
        const RECT* r        = reinterpret_cast<const RECT*>(lparam);
        const auto  mons     = enumerate_monitor_rects();
        const ScreenRect safe = clamp_rect_to_monitors({r->left, r->top, r->right, r->bottom}, mons, true);
        ::SetWindowPos(h, nullptr, safe.left, safe.top, safe.width(), safe.height(),
                       SWP_NOZORDER | SWP_NOACTIVATE);
        if (ui_ && next_dpi > 0.0f && ui_->set_scale(next_dpi)) {
            gpu_.update_atlas(*ui_);
            ui_->invalidate();
        }
        return 0;
    }
    case WM_SIZE:
        resized_ = true;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        close_requested_ = true;
        return 0;
    default:
        break;
    }
    return ::DefWindowProcW(h, msg, wparam, lparam);
}

} // namespace vrctt::platform
