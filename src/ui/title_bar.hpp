#pragma once

#include "pipeline/coordinator.hpp"
#include "platform/window.hpp"
#include "ui/painter.hpp"

#include <functional>

namespace vrctt::ui {

struct TitleBarActions {
    std::function<void()> on_toggle_hud;
    std::function<void()> on_toggle_compact;
};

class TitleBar {
public:
    void frame(Painter& p,
               platform::Window& win,
               const core::Settings& settings,
               const pipeline::PipelineSnapshot& snap,
               const strata::rect& area,
               const TitleBarActions& actions);

    [[nodiscard]] platform::HitZone hit_test(strata::vec2 pt) const;

private:
    strata::rect area_{};
    strata::rect quick_bar_{};
    strata::rect min_{}, max_{}, close_{};
};

} // namespace vrctt::ui
