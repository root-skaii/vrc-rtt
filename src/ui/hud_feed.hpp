#pragma once

#include "pipeline/coordinator.hpp"
#include "strata/context.hpp"
#include "ui/fonts.hpp"
#include "ui/theme.hpp"

#include <cstddef>
#include <string_view>

namespace vrctt::ui {

struct VrHudStyle {
    int              font_delta{0};   // -1 compact, 0 normal, +1 large
    bool             auto_scroll{true};
    bool             grab_armed{false};
    bool             grabbing{false};
    std::string_view anchor_badge;    // e.g. "Face", "Left Arm", "World"
    std::string_view hint_badge;      // optional subtle status hint
};

[[nodiscard]] std::size_t hud_feed_signature(const pipeline::PipelineSnapshot& snap) noexcept;

// Draws the scrollable transcript feed inside an already-open Strata window.
// Returns true when the feed signature changed from `last_sig`.
bool draw_hud_feed_body(strata::context&                  ui,
                        const Theme&                      theme,
                        const FontSet&                    fonts,
                        const pipeline::PipelineSnapshot& snap,
                        int                               font_delta,
                        bool                              auto_scroll,
                        std::size_t&                      last_sig,
                        int&                              settle_frames);

// Draws the complete self-contained VR HUD panel (rounded card, header bar, live feed, border)
// targeting a transparent RGBA offscreen texture.
void draw_vr_hud_card(strata::context&                  ui,
                      const Theme&                      theme,
                      const FontSet&                    fonts,
                      const pipeline::PipelineSnapshot& snap,
                      const VrHudStyle&                 style,
                      std::size_t&                      last_sig,
                      int&                              settle_frames);

} // namespace vrctt::ui
