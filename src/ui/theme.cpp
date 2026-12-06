#include "ui/theme.hpp"

#include "strata/themes.hpp"

#include <algorithm>

namespace vrctt::ui {

namespace {

using strata::color;

constexpr color rgb(std::uint32_t hex, std::uint8_t a = 255) noexcept
{
    return color{static_cast<std::uint8_t>(hex >> 16), static_cast<std::uint8_t>(hex >> 8),
                 static_cast<std::uint8_t>(hex), a};
}

} // namespace

Theme::Theme()
{
    // Low-glare, eye-comfortable matte charcoal-slate palette.
    // Avoids pitch-black / pure-white halation and neon saturation while passing WCAG AA & APCA.
    pal_.window       = rgb(0x16181d);
    pal_.title_bar    = rgb(0x1a1d24);
    pal_.rail         = rgb(0x181b21);
    pal_.surface      = rgb(0x1c1f26);
    pal_.card         = rgb(0x22262f);
    pal_.raised       = rgb(0x292e39);
    pal_.border       = rgb(0x313746);
    pal_.divider      = rgb(0x262a34);

    pal_.text         = rgb(0xe2e5ec);
    pal_.text_dim     = rgb(0xa6afbf);
    pal_.text_faint   = rgb(0x8791a4);

    pal_.accent       = rgb(0x7ea6e0);
    pal_.accent_hover = rgb(0x96b8e8);
    pal_.accent_soft  = rgb(0x7ea6e0, 34);
    pal_.on_accent    = rgb(0x12151c);

    pal_.hover        = rgb(0xffffff, 15);
    pal_.pressed      = rgb(0xffffff, 26);
    pal_.close_hover  = rgb(0xb8404a);
    pal_.success      = rgb(0x73be8e);
    pal_.warning      = rgb(0xdfb06b);
    pal_.danger       = rgb(0xe2868f);
    pal_.peer_accent  = rgb(0x6db8a8);
    pal_.peer_soft    = rgb(0x6db8a8, 30);

    strata::style s = strata::themes::obsidian();
    s.padding       = tokens::space_md;
    s.item_spacing  = tokens::space_sm;
    s.rounding      = tokens::radius_md;
    s.border_width  = 1.0f;
    s.shadow_blur   = 12.0f;
    s.gradient      = 0.0f;
    s.frame_padding = {9.0f, 4.0f};
    s.window_bg     = pal_.surface;
    s.title_bg      = pal_.title_bar;
    s.border        = pal_.border;
    s.widget_bg     = pal_.raised;
    s.widget_hover  = rgb(0x313745);
    s.widget_active = rgb(0x3a4152);
    s.widget_border = rgb(0x3d4456);
    s.accent        = pal_.accent;
    s.accent_hover  = pal_.accent_hover;
    s.text          = pal_.text;
    s.text_dim      = pal_.text_dim;
    s.shadow        = color{0, 0, 0, 120};
    s.modal_dim     = color{0, 0, 0, 135};
    s.success       = pal_.success;
    s.warning       = pal_.warning;
    s.error         = pal_.danger;
    s.text_contrast = 0.10f;
    s.corner_shape  = strata::corner_kind::round;
    s.series        = {pal_.accent, pal_.peer_accent, pal_.warning, pal_.danger, pal_.success, rgb(0xa89cd6)};
    style_          = s;
}

} // namespace vrctt::ui
