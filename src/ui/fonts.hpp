#pragma once

#include "strata/context.hpp"

#include <expected>

namespace vrctt::ui {

struct FontSet {
    strata::font_id body  = 0; // 14px UI body (multilingual dynamic)
    strata::font_id icons = 1; // 16px Segoe Fluent / MDL2 icons
    strata::font_id bold    = 2; // 14px bold
    strata::font_id caption = 3; // 12px captions & badges
    strata::font_id tile    = 4; // 12px titlebar / compact icons
    strata::font_id large  = 5; // 15.5px primary conversation translation text
    strata::font_id title  = 6; // 17px bold headings
    strata::font_id mono   = 7; // 12px Consolas logs & metrics
    strata::font_id xlarge = 8; // 19px large HUD / VR primary translation text
};

[[nodiscard]] std::expected<strata::context, strata::font_error> create_context(const strata::style& style, float scale);

} // namespace vrctt::ui
