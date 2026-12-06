#pragma once

#include "strata/platform/win32.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>

namespace vrctt::platform {

enum class HitZone : std::uint8_t {
    client,
    caption,
    maximize_button,
};

// Frameless Win32 top-level window following PrismFS architecture:
// borderless custom title bar while keeping Snap Layouts, Aero Snap, DWM shadow, resize borders, and DPI scaling.
class Window {
public:
    struct Config {
        std::string_view title{"VRC-RTT"};
        int              width{960};
        int              height{620};
    };

    Window() = default;
    ~Window();
    Window(const Window&)            = delete;
    Window& operator=(const Window&) = delete;

    [[nodiscard]] bool create(const Config& cfg);
    void               show();
    void               show_blank(std::uint32_t rgb);

    [[nodiscard]] static bool pump_messages();
    static void               wait_messages(std::uint32_t timeout_ms);

    [[nodiscard]] bool closed() const noexcept { return quit_; }
    [[nodiscard]] bool take_activity() noexcept { return std::exchange(activity_, false); }
    void               wake() const noexcept;
    static void        wake_handle(void* hwnd) noexcept;
    [[nodiscard]] std::function<void()> waker() const;

    [[nodiscard]] void*                 handle() const noexcept { return hwnd_; }
    [[nodiscard]] strata::win32_platform& input() noexcept { return platform_; }
    [[nodiscard]] float                 dpi_scale() const noexcept { return platform_.dpi_scale(); }
    void                                set_logical_scale(float s) noexcept { logical_scale_ = s; }
    [[nodiscard]] float                 logical_scale() const noexcept { return logical_scale_ > 0.0f ? logical_scale_ : platform_.dpi_scale(); }

    [[nodiscard]] bool minimized() const noexcept { return minimized_; }
    [[nodiscard]] bool maximized() const noexcept;
    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] std::pair<int, int> logical_size() const;

    [[nodiscard]] bool  take_resized() noexcept { return std::exchange(resized_, false); }
    [[nodiscard]] float take_dpi_change() noexcept { return std::exchange(pending_dpi_, 0.0f); }

    void minimize() const noexcept;
    void toggle_maximize() const noexcept;
    void request_close() const noexcept;
    void set_dark_frame(bool dark) const noexcept;

    [[nodiscard]] bool maximize_hovered() const noexcept { return max_hover_; }
    [[nodiscard]] bool maximize_pressed() const noexcept { return max_down_; }

    std::function<HitZone(strata::vec2 logical)> hit_test;
    std::function<void()>                        on_live_resize;
    std::function<void()>                        on_bounds_changed;

private:
    static std::intptr_t __stdcall proc(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam);
    std::intptr_t                  handle_message(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam);
    [[nodiscard]] std::intptr_t    nc_hit_test(std::intptr_t lparam) const;

    void*                  hwnd_{};
    struct WakeState {
        std::atomic<void*> hwnd{nullptr};
        std::atomic<bool>  pending{false};
    };
    std::shared_ptr<WakeState> wake_state_{std::make_shared<WakeState>()};
    strata::win32_platform platform_;
    bool                   quit_{};
    bool                   activity_{true};
    bool                   active_{true};
    bool                   minimized_{};
    bool                   resized_{};
    bool                   sizing_{};
    bool                   max_hover_{};
    bool                   max_down_{};
    float                  pending_dpi_{};
    float                  logical_scale_{};
};

} // namespace vrctt::platform
