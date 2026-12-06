#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace vrctt::platform {

struct ScreenRect {
    int left{};
    int top{};
    int right{};
    int bottom{};

    [[nodiscard]] constexpr int width() const noexcept { return right - left; }
    [[nodiscard]] constexpr int height() const noexcept { return bottom - top; }
    [[nodiscard]] constexpr bool valid() const noexcept { return right > left && bottom > top; }
};

// Enumerates all currently active Windows monitors (full display rectangles).
[[nodiscard]] std::vector<ScreenRect> enumerate_monitor_rects();

// Returns true iff every pixel of `r` lies inside the union of `monitors`.
[[nodiscard]] bool is_rect_fully_on_monitors(const ScreenRect& r, std::span<const ScreenRect> monitors) noexcept;

// Clamps a rectangle of size (r.width(), r.height()) so that 0 pixels extend outside the union of `monitors`.
// - When `allow_bridge` is true (interactive dragging), the rectangle may smoothly cross shared edges between
//   adjacent monitors while still guaranteeing 100% coverage inside the monitor union (never entering dead zones).
// - When `allow_bridge` is false (initial placement / restore), if the rectangle is not already 100% covered
//   by the monitor union, it snaps cleanly inside the best/nearest single monitor (and shrinks size if needed).
[[nodiscard]] ScreenRect clamp_rect_to_monitors(const ScreenRect&           r,
                                                std::span<const ScreenRect> monitors,
                                                bool                        allow_bridge = true) noexcept;

// Clamps a rectangle being resized on edge `edge` (WMSZ_LEFT..WMSZ_BOTTOMRIGHT) so no edge extends past valid screens
// while respecting `min_w` / `min_h`.
[[nodiscard]] ScreenRect clamp_sizing_rect_to_monitors(const ScreenRect&           r,
                                                       int                         wmsz_edge,
                                                       int                         min_w,
                                                       int                         min_h,
                                                       std::span<const ScreenRect> monitors) noexcept;

} // namespace vrctt::platform
