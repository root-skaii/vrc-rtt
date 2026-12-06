#pragma once

#include "pipeline/coordinator.hpp"
#include "platform/gpu.hpp"
#include "strata/context.hpp"
#include "strata/platform/win32.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace vrctt::ui {
class Theme;
}

namespace vrctt::platform {

// Always-on-top frameless translucent Mini-HUD window for reading JA->RU and outgoing status while playing Desktop VRChat.
class HudWindow {
public:
    HudWindow() = default;
    ~HudWindow();
    HudWindow(const HudWindow&)            = delete;
    HudWindow& operator=(const HudWindow&) = delete;

    bool create(const std::shared_ptr<Gpu::SharedDevice>& shared_gpu, const ui::Theme& theme,
                int x, int y, int w, int h, float opacity, bool click_through);
    void destroy();

    void set_visible(bool show);
    [[nodiscard]] bool visible() const noexcept { return visible_; }

    void set_opacity(float opacity);
    void set_click_through(bool on);
    void set_auto_scroll(bool on);
    void set_font_delta(int delta);
    [[nodiscard]] bool auto_scroll() const noexcept { return auto_scroll_; }
    void sync_theme(const ui::Theme& theme);

    // Renders a frame if visible and changed. Returns false if close button clicked.
    bool step(const pipeline::PipelineSnapshot& snap, const ui::Theme& theme, bool force_draw = false);

    void get_bounds(int& x, int& y, int& w, int& h) const;
    void ensure_on_screen();

    std::function<void()>     on_bounds_changed;
    std::function<void(bool)> on_auto_scroll_changed;
    std::function<void(bool)> on_click_through_changed;
    std::function<void(int)>  on_font_delta_changed;

private:
    static std::intptr_t __stdcall proc(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam);
    std::intptr_t                  handle_message(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam);

    void*                          hwnd_{};
    strata::win32_platform         platform_;
    Gpu                            gpu_;
    std::optional<strata::context> ui_;
    bool                           visible_{false};
    bool                           resized_{false};
    bool                           click_through_{false};
    bool                           close_requested_{false};
    bool                           auto_scroll_{true};
    int                            font_delta_{0};
    std::size_t                    hud_last_sig_{0};
    int                            hud_settle_frames_{0};
    float                          opacity_{0.86f};
    strata::rect                   font_rect_{};
    strata::rect                   lock_rect_{};
    strata::rect                   auto_rect_{};
    strata::rect                   close_rect_{};
    strata::rect                   drag_bar_rect_{};
};

} // namespace vrctt::platform
