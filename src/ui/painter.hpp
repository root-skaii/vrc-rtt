#pragma once

#include "ui/flags.hpp"
#include "ui/fonts.hpp"
#include "ui/theme.hpp"

#include <cmath>
#include <string_view>

namespace vrctt::ui {

namespace glyph {
inline constexpr char32_t sun        = 0xe706;
inline constexpr char32_t chevron_d  = 0xe70d;
inline constexpr char32_t edit       = 0xe70f;
inline constexpr char32_t add        = 0xe710;
inline constexpr char32_t close      = 0xe711;
inline constexpr char32_t settings   = 0xe713;
inline constexpr char32_t hud        = 0xe714;
inline constexpr char32_t pin        = 0xe718;
inline constexpr char32_t link       = 0xe71b;
inline constexpr char32_t filter     = 0xe71c;
inline constexpr char32_t mic        = 0xe720;
inline constexpr char32_t search     = 0xe721;
inline constexpr char32_t send       = 0xe724;
inline constexpr char32_t refresh    = 0xe72c;
inline constexpr char32_t lock       = 0xe72e;
inline constexpr char32_t check      = 0xe73e;
inline constexpr char32_t trash      = 0xe74d;
inline constexpr char32_t cloud      = 0xe753;
inline constexpr char32_t speaker    = 0xe767;
inline constexpr char32_t play       = 0xe768;
inline constexpr char32_t pause      = 0xe769;
inline constexpr char32_t globe      = 0xe774;
inline constexpr char32_t warn       = 0xe7ba;
inline constexpr char32_t translate  = 0xe7c1;
inline constexpr char32_t desktop    = 0xe7f4;
inline constexpr char32_t models     = 0xe80a;
inline constexpr char32_t download   = 0xe896;
inline constexpr char32_t doc        = 0xe8a5;
inline constexpr char32_t swap       = 0xe8ab;
inline constexpr char32_t chat       = 0xe8bd;
inline constexpr char32_t window_x   = 0xe8bb;
inline constexpr char32_t copy       = 0xe8c8;
inline constexpr char32_t glossary   = 0xe8fd;
inline constexpr char32_t minimize   = 0xe921;
inline constexpr char32_t maximize   = 0xe922;
inline constexpr char32_t restore    = 0xe923;
inline constexpr char32_t diagnostics = 0xe943;
inline constexpr char32_t lightning  = 0xe945;
inline constexpr char32_t info       = 0xe946;
inline constexpr char32_t chip       = 0xe950;
inline constexpr char32_t speed      = 0xe9d9;
inline constexpr char32_t sliders    = 0xe9e9;
inline constexpr char32_t shield     = 0xea18;
} // namespace glyph

[[nodiscard]] std::string_view glyph_utf8(char32_t cp, char (&buf)[5]) noexcept;

class Painter {
public:
    Painter(strata::context& ui, const Theme& theme, const FontSet& fonts, const FlagAtlas* flags = nullptr)
        : ui_{ui}, theme_{theme}, fonts_{fonts}, flags_{flags}
    {
    }

    [[nodiscard]] strata::draw_list& dl() const noexcept { return ui_.draw(); }
    [[nodiscard]] const Palette&     pal() const noexcept { return theme_.pal(); }
    [[nodiscard]] const Metrics&     metrics() const noexcept { return theme_.metrics(); }
    [[nodiscard]] const FontSet&     fonts() const noexcept { return fonts_; }
    [[nodiscard]] strata::context&   ui() const noexcept { return ui_; }

    [[nodiscard]] strata::vec2 measure(strata::font_id f, std::string_view s) const noexcept { return ui_.font().measure(f, s); }
    [[nodiscard]] float        line_height(strata::font_id f) const noexcept { return ui_.font().line_height(f); }

    float text_left(const strata::rect& r, std::string_view s, strata::color c, strata::font_id f, float pad = 0.0f) const;
    float text_right(const strata::rect& r, std::string_view s, strata::color c, strata::font_id f, float pad = 0.0f) const;
    void  text_center(const strata::rect& r, std::string_view s, strata::color c, strata::font_id f) const;

    void glyph_center(const strata::rect& r, char32_t g, strata::color c, strata::font_id f) const;
    void glyph_center(const strata::rect& r, char32_t g, strata::color c) const { glyph_center(r, g, c, fonts_.icons); }

    void draw_flag(const strata::rect& r, std::string_view lang_code, float radius = 2.5f) const
    {
        if (flags_ != nullptr) {
            flags_->draw(dl(), r, lang_code, radius);
        } else {
            dl().rect_filled(r, pal().accent_soft, radius);
            dl().rect_outline(r, pal().border, radius, 1.0f);
        }
    }

    [[nodiscard]] strata::card_scope card(std::string_view title, char32_t icon) const
    {
        char buf[5];
        return ui_.card(title, glyph_utf8(icon, buf), fonts_.tile);
    }

    bool icon_btn(char32_t icon,
                  std::string_view label,
                  strata::button_variant variant = strata::button_variant::standard) const
    {
        char buf[5];
        return ui_.icon_button(fonts_.tile, glyph_utf8(icon, buf), label, variant);
    }

    // Offsets a single-row widget/hstack inside a taller multi-line row column to match its exact vertical center.
    template <class Fn>
    void vcenter(float col_height, float item_height, Fn&& draw_fn) const
    {
        const float dy = std::floor((col_height - item_height) * 0.5f);
        if (dy >= 1.0f) {
            ui_.push_var(strata::style_var::item_spacing, 0.0f);
            ui_.spacing(dy);
            draw_fn();
            ui_.pop_var();
        } else {
            draw_fn();
        }
    }

    // Centers page content cleanly up to `max_width` using `content_width()` (accounts for active scrollbars).
    template <class Fn>
    void centered_column(float max_width, Fn&& draw_fn) const
    {
        const float avail_w = ui_.content_width();
        const float col_w   = std::min(avail_w, max_width);
        const float margin  = std::floor(std::max(0.0f, (avail_w - col_w) * 0.5f));
        if (margin >= 4.0f) {
            if (auto r = ui_.row({strata::col_fixed(margin), strata::col_fixed(col_w), strata::col_fixed(margin)}, 0.0f)) {
                ui_.row_next();
                draw_fn();
            }
        } else {
            draw_fn();
        }
    }

private:
    strata::context& ui_;
    const Theme&     theme_;
    FontSet          fonts_;
    const FlagAtlas* flags_{nullptr};
};

} // namespace vrctt::ui
