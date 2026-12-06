#pragma once

#include "strata/context.hpp"

#include <string_view>

namespace vrctt::ui {

class PanelScope {
public:
    PanelScope(strata::context& ui, std::string_view id, const strata::rect& r, float pad = 0.0f, float spacing = 0.0f)
        : ui_{ui}
    {
        ui_.push_var(strata::style_var::padding, pad);
        ui_.push_var(strata::style_var::item_spacing, spacing);
        using strata::window_flags;
        open_ = ui_.begin_window(id, r.min, r.size(),
                                 window_flags::placed | window_flags::no_title_bar |
                                     window_flags::no_background | window_flags::no_collapse);
    }
    ~PanelScope()
    {
        ui_.end_window();
        ui_.pop_var(2);
    }
    PanelScope(const PanelScope&)            = delete;
    PanelScope& operator=(const PanelScope&) = delete;

    [[nodiscard]] explicit operator bool() const noexcept { return open_; }

private:
    strata::context& ui_;
    bool             open_{};
};

} // namespace vrctt::ui
