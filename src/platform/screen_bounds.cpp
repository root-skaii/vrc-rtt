#include "platform/screen_bounds.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

namespace vrctt::platform {

namespace {

constexpr int k_max_monitors = 32;

[[nodiscard]] ScreenRect clamp_inside_box(const ScreenRect& r, const ScreenRect& box) noexcept
{
    const int w = std::min(std::max(1, r.width()), std::max(1, box.width()));
    const int h = std::min(std::max(1, r.height()), std::max(1, box.height()));
    const int x = std::clamp(r.left, box.left, box.right - w);
    const int y = std::clamp(r.top, box.top, box.bottom - h);
    return {x, y, x + w, y + h};
}

[[nodiscard]] std::int64_t dist2_origin(const ScreenRect& a, const ScreenRect& b) noexcept
{
    const std::int64_t dx = static_cast<std::int64_t>(a.left) - static_cast<std::int64_t>(b.left);
    const std::int64_t dy = static_cast<std::int64_t>(a.top) - static_cast<std::int64_t>(b.top);
    return dx * dx + dy * dy;
}

[[nodiscard]] std::int64_t overlap_area(const ScreenRect& a, const ScreenRect& b) noexcept
{
    const int x0 = std::max(a.left, b.left);
    const int y0 = std::max(a.top, b.top);
    const int x1 = std::min(a.right, b.right);
    const int y1 = std::min(a.bottom, b.bottom);
    if (x1 <= x0 || y1 <= y0) { return 0; }
    return static_cast<std::int64_t>(x1 - x0) * static_cast<std::int64_t>(y1 - y0);
}

BOOL CALLBACK enum_monitors_cb(HMONITOR mon, HDC, LPRECT, LPARAM lparam)
{
    auto*       out = reinterpret_cast<std::vector<ScreenRect>*>(lparam);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(mon, &mi)) {
        const ScreenRect r{mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom};
        if (r.valid()) { out->push_back(r); }
    }
    return TRUE;
}

} // namespace

std::vector<ScreenRect> enumerate_monitor_rects()
{
    std::vector<ScreenRect> out;
    out.reserve(4);
    ::EnumDisplayMonitors(nullptr, nullptr, &enum_monitors_cb, reinterpret_cast<LPARAM>(&out));
    if (out.empty()) {
        const int w = std::max(640, ::GetSystemMetrics(SM_CXSCREEN));
        const int h = std::max(480, ::GetSystemMetrics(SM_CYSCREEN));
        out.push_back({0, 0, w, h});
    }
    return out;
}

bool is_rect_fully_on_monitors(const ScreenRect& r, std::span<const ScreenRect> monitors) noexcept
{
    if (!r.valid() || monitors.empty()) { return false; }

    // Fast path: fully contained inside a single monitor.
    for (const ScreenRect& m : monitors) {
        if (m.valid() && r.left >= m.left && r.top >= m.top && r.right <= m.right && r.bottom <= m.bottom) {
            return true;
        }
    }

    // Exact area-coverage check via coordinate compression of intersections with `r` (zero heap allocation).
    std::array<int, k_max_monitors * 2 + 2> xs{};
    std::array<int, k_max_monitors * 2 + 2> ys{};
    std::size_t                             nx = 0;
    std::size_t                             ny = 0;
    xs[nx++]                                   = r.left;
    xs[nx++]                                   = r.right;
    ys[ny++]                                   = r.top;
    ys[ny++]                                   = r.bottom;

    std::array<ScreenRect, k_max_monitors> clipped{};
    std::size_t                            nc = 0;
    for (const ScreenRect& m : monitors) {
        if (!m.valid()) { continue; }
        const int x0 = std::max(r.left, m.left);
        const int y0 = std::max(r.top, m.top);
        const int x1 = std::min(r.right, m.right);
        const int y1 = std::min(r.bottom, m.bottom);
        if (x1 > x0 && y1 > y0 && nc < k_max_monitors) {
            clipped[nc++] = {x0, y0, x1, y1};
            xs[nx++]      = x0;
            xs[nx++]      = x1;
            ys[ny++]      = y0;
            ys[ny++]      = y1;
        }
    }
    if (nc == 0) { return false; }

    std::sort(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(nx));
    nx = static_cast<std::size_t>(std::unique(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(nx)) - xs.begin());
    std::sort(ys.begin(), ys.begin() + static_cast<std::ptrdiff_t>(ny));
    ny = static_cast<std::size_t>(std::unique(ys.begin(), ys.begin() + static_cast<std::ptrdiff_t>(ny)) - ys.begin());

    // Every elementary grid cell inside `r` must be covered by at least one clipped monitor rect.
    for (std::size_t ix = 0; ix + 1 < nx; ++ix) {
        const int cx0 = xs[ix];
        const int cx1 = xs[ix + 1];
        for (std::size_t iy = 0; iy + 1 < ny; ++iy) {
            const int cy0     = ys[iy];
            const int cy1     = ys[iy + 1];
            bool      covered = false;
            for (std::size_t k = 0; k < nc; ++k) {
                const ScreenRect& c = clipped[k];
                if (c.left <= cx0 && c.right >= cx1 && c.top <= cy0 && c.bottom >= cy1) {
                    covered = true;
                    break;
                }
            }
            if (!covered) { return false; }
        }
    }
    return true;
}

ScreenRect clamp_rect_to_monitors(const ScreenRect&           r,
                                  std::span<const ScreenRect> monitors,
                                  bool                        allow_bridge) noexcept
{
    if (monitors.empty() || !r.valid()) { return r; }

    // If every pixel of `r` is already inside the monitor union, no adjustment needed.
    if (is_rect_fully_on_monitors(r, monitors)) {
        return r;
    }

    ScreenRect   best      = r;
    std::int64_t best_dist = std::numeric_limits<std::int64_t>::max();
    bool         have_best = false;

    auto consider = [&](const ScreenRect& box) {
        if (!box.valid()) { return; }
        // Only use bridge boxes that can fit the full rectangle without shrinking it.
        const ScreenRect cand = clamp_inside_box(r, box);
        const std::int64_t d  = dist2_origin(r, cand);
        if (!have_best || d < best_dist) {
            best      = cand;
            best_dist = d;
            have_best = true;
        }
    };

    // 1. Single-monitor candidates (always valid, even if shrinking is required on tiny screens).
    for (const ScreenRect& m : monitors) {
        consider(m);
    }

    // 2. Adjacent-monitor bridge candidates (allows seamless dragging across 2nd/3rd/etc. monitors
    //    without ever allowing even 1px into off-screen dead zones).
    if (allow_bridge) {
        const int rw = r.width();
        const int rh = r.height();
        for (std::size_t i = 0; i < monitors.size(); ++i) {
            const ScreenRect& a = monitors[i];
            if (!a.valid()) { continue; }
            for (std::size_t j = i + 1; j < monitors.size(); ++j) {
                const ScreenRect& b = monitors[j];
                if (!b.valid()) { continue; }

                // Horizontally touching monitors (left/right neighbors)
                if (a.right == b.left || b.right == a.left) {
                    const int        lo_x = std::min(a.left, b.left);
                    const int        hi_x = std::max(a.right, b.right);
                    const int        lo_y = std::max(a.top, b.top);
                    const int        hi_y = std::min(a.bottom, b.bottom);
                    const ScreenRect bridge{lo_x, lo_y, hi_x, hi_y};
                    if (bridge.width() >= rw && bridge.height() >= rh) {
                        consider(bridge);
                    }
                }
                // Vertically touching monitors (top/bottom neighbors)
                if (a.bottom == b.top || b.bottom == a.top) {
                    const int        lo_x = std::max(a.left, b.left);
                    const int        hi_x = std::min(a.right, b.right);
                    const int        lo_y = std::min(a.top, b.top);
                    const int        hi_y = std::max(a.bottom, b.bottom);
                    const ScreenRect bridge{lo_x, lo_y, hi_x, hi_y};
                    if (bridge.width() >= rw && bridge.height() >= rh) {
                        consider(bridge);
                    }
                }
            }
        }
    }

    return best;
}

ScreenRect clamp_sizing_rect_to_monitors(const ScreenRect&           r,
                                         int                         wmsz_edge,
                                         int                         min_w,
                                         int                         min_h,
                                         std::span<const ScreenRect> monitors) noexcept
{
    ScreenRect out = r;

    // Enforce minimum size along the edge(s) being dragged.
    if (out.width() < min_w) {
        if (wmsz_edge == WMSZ_LEFT || wmsz_edge == WMSZ_TOPLEFT || wmsz_edge == WMSZ_BOTTOMLEFT) {
            out.left = out.right - min_w;
        } else {
            out.right = out.left + min_w;
        }
    }
    if (out.height() < min_h) {
        if (wmsz_edge == WMSZ_TOP || wmsz_edge == WMSZ_TOPLEFT || wmsz_edge == WMSZ_TOPRIGHT) {
            out.top = out.bottom - min_h;
        } else {
            out.bottom = out.top + min_h;
        }
    }

    if (monitors.empty() || is_rect_fully_on_monitors(out, monitors)) {
        return out;
    }

    // Find the monitor (or largest-overlap monitor) containing most of the window and clamp the dragged edge(s) to it.
    ScreenRect   anchor    = monitors[0];
    std::int64_t best_area = -1;
    for (const ScreenRect& m : monitors) {
        const std::int64_t a = overlap_area(out, m);
        if (a > best_area) {
            best_area = a;
            anchor    = m;
        }
    }

    // Expand anchor across touching monitors along axes that remain fully covered.
    ScreenRect limit = anchor;
    for (const ScreenRect& m : monitors) {
        if (!m.valid()) { continue; }
        if ((m.right == limit.left || m.left == limit.right) && m.top <= out.top && m.bottom >= out.bottom) {
            limit.left  = std::min(limit.left, m.left);
            limit.right = std::max(limit.right, m.right);
        }
        if ((m.bottom == limit.top || m.top == limit.bottom) && m.left <= out.left && m.right >= out.right) {
            limit.top    = std::min(limit.top, m.top);
            limit.bottom = std::max(limit.bottom, m.bottom);
        }
    }

    out.left   = std::max(out.left, limit.left);
    out.right  = std::min(out.right, limit.right);
    out.top    = std::max(out.top, limit.top);
    out.bottom = std::min(out.bottom, limit.bottom);

    if (out.width() < min_w || out.height() < min_h || !is_rect_fully_on_monitors(out, monitors)) {
        out = clamp_rect_to_monitors(out, monitors, true);
    }
    return out;
}

} // namespace vrctt::platform
