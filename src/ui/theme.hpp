#pragma once

#include "strata/context.hpp"

namespace vrctt::ui {

namespace tokens {
inline constexpr float space_xs = 4.0f;
inline constexpr float space_sm = 6.0f;
inline constexpr float space_md = 10.0f;
inline constexpr float space_lg = 12.0f;
inline constexpr float space_xl = 16.0f;

inline constexpr float radius_sm   = 5.0f;
inline constexpr float radius_md   = 6.0f;
inline constexpr float radius_lg   = 8.0f;
inline constexpr float radius_pill = 11.0f;

inline constexpr float hit_sm           = 26.0f;
inline constexpr float hit_md           = 30.0f;
inline constexpr float max_readable_col = 820.0f;
inline constexpr float max_page_col     = 960.0f;
} // namespace tokens

struct Palette {
    strata::color window;
    strata::color title_bar;
    strata::color rail;
    strata::color surface;
    strata::color card;
    strata::color raised;
    strata::color border;
    strata::color divider;

    strata::color text;
    strata::color text_dim;
    strata::color text_faint;

    strata::color accent;
    strata::color accent_hover;
    strata::color accent_soft;
    strata::color on_accent;

    strata::color hover;
    strata::color pressed;
    strata::color close_hover;
    strata::color success;
    strata::color warning;
    strata::color danger;
    strata::color peer_accent;
    strata::color peer_soft;
};

struct Metrics {
    float title_bar   = 36.0f;
    float rail_width  = 58.0f;
    float caption_btn = 40.0f;
    float gap         = tokens::space_md;
    float radius      = tokens::radius_md;
};

class Theme {
public:
    Theme();

    [[nodiscard]] bool                 dark() const noexcept { return true; }
    [[nodiscard]] const Palette&       pal() const noexcept { return pal_; }
    [[nodiscard]] const Metrics&       metrics() const noexcept { return metrics_; }
    [[nodiscard]] const strata::style& style() const noexcept { return style_; }

private:
    Palette       pal_{};
    Metrics       metrics_{};
    strata::style style_{};
};

} // namespace vrctt::ui
