#include "ui/hud_feed.hpp"

#include "core/languages.hpp"
#include "ui/painter.hpp"

#include <algorithm>
#include <format>

namespace vrctt::ui {

namespace {

[[nodiscard]] std::size_t hash_combine_sv(std::size_t seed, std::string_view sv) noexcept
{
    seed ^= sv.size() * 11400714819323198485ull;
    for (unsigned char c : sv) {
        seed = (seed ^ c) * 1099511628211ull;
    }
    return seed;
}

} // namespace

std::size_t hud_feed_signature(const pipeline::PipelineSnapshot& snap) noexcept
{
    std::size_t sig = snap.items.size() * 1315423911u;
    sig             = hash_combine_sv(sig, snap.live_mic_partial);
    sig             = hash_combine_sv(sig, snap.live_peer_partial);
    sig             = hash_combine_sv(sig, snap.my_language);
    sig             = hash_combine_sv(sig, snap.target_language);
    sig ^= static_cast<std::size_t>(snap.vrchat_muted) << 1u;
    sig ^= static_cast<std::size_t>(snap.mic_speaking) << 2u;
    if (!snap.items.empty()) {
        const auto& last = snap.items.back();
        sig ^= last.id * 31u;
        sig = hash_combine_sv(sig, last.translated_text);
        sig = hash_combine_sv(sig, last.source_text);
    }
    return sig;
}

bool draw_hud_feed_body(strata::context&                  ui,
                        const Theme&                      theme,
                        const FontSet&                    fonts,
                        const pipeline::PipelineSnapshot& snap,
                        int                               font_delta,
                        bool                              auto_scroll,
                        std::size_t&                      last_sig,
                        int&                              settle_frames)
{
    const auto&       pal     = theme.pal();
    const std::size_t sig     = hud_feed_signature(snap);
    const bool        changed = (sig != last_sig);
    if (changed) {
        last_sig = sig;
        if (auto_scroll) { settle_frames = 3; }
    }

    const auto&       my_l     = core::find_language(snap.my_language);
    const auto&       tg_l     = core::find_language(snap.target_language);
    const std::size_t max_show = 24;
    const std::size_t start    = snap.items.size() > max_show ? snap.items.size() - max_show : 0;

    // Monotonic size progression using the same Regular face across Compact / Normal / Large
    // so changing HUD text size never flips font weight (Regular <-> Bold).
    const strata::font_id primary_f   = (font_delta > 0) ? fonts.xlarge : ((font_delta < 0) ? fonts.body : fonts.large);
    const strata::font_id secondary_f = (font_delta > 0) ? fonts.large : ((font_delta < 0) ? fonts.caption : fonts.body);

    if (snap.items.empty() && snap.live_peer_partial.empty() && snap.live_mic_partial.empty()) {
        auto f = ui.with_font(secondary_f);
        ui.text_dim(std::format("Waiting for {} or {} speech...", my_l.name, tg_l.name));
    } else {
        for (std::size_t i = start; i < snap.items.size(); ++i) {
            const auto& it   = snap.items[i];
            const bool  mine = (it.dir == core::UtteranceDirection::outgoing);
            ui.push_id(it.id);
            {
                auto f = ui.with_font(primary_f);
                ui.text_wrapped_colored(mine ? pal.accent_hover : pal.text,
                                        std::format("{} {}", mine ? "You:" : "VRC:", it.translated_text));
            }
            if (!it.source_text.empty()) {
                auto f = ui.with_font(secondary_f);
                ui.text_wrapped_colored(pal.text_dim, it.source_text);
            }
            if (i + 1 < snap.items.size() || !snap.live_peer_partial.empty() || !snap.live_mic_partial.empty()) {
                ui.separator();
            }
            ui.pop_id();
        }

        if (!snap.live_peer_partial.empty()) {
            auto f = ui.with_font(secondary_f);
            ui.text_wrapped_colored(pal.peer_accent, std::format("[{}...] {}", tg_l.short_code, snap.live_peer_partial));
        }
        if (!snap.live_mic_partial.empty()) {
            auto f = ui.with_font(secondary_f);
            ui.text_wrapped_colored(pal.accent_hover, std::format("[{}...] {}", my_l.short_code, snap.live_mic_partial));
        }
    }

    if (auto_scroll) {
        ui.set_scroll_y(1.0e9f);
        if (settle_frames > 0) {
            --settle_frames;
            ui.invalidate();
        }
    }
    return changed;
}

void draw_vr_hud_card(strata::context&                  ui,
                      const Theme&                      theme,
                      const FontSet&                    fonts,
                      const pipeline::PipelineSnapshot& snap,
                      const VrHudStyle&                 style,
                      std::size_t&                      last_sig,
                      int&                              settle_frames)
{
    const auto&        pal   = theme.pal();
    const strata::vec2 ds    = ui.display_size();
    const float        pad   = 6.0f;
    const strata::rect card{{pad, pad}, {std::max(pad + 64.0f, ds.x - pad), std::max(pad + 64.0f, ds.y - pad)}};
    const float        bar_h = 34.0f;
    const float        rad   = 12.0f;

    // 0. Full rounded card backdrop on background layer (not clipped to header bar)
    {
        auto bg = ui.layer(strata::layer::background);
        ui.draw().rect_filled(card, pal.window.scaled_alpha(0.95f), rad);
    }

    // 1. Header bar
    ui.push_var(strata::style_var::padding, 0.0f);
    ui.push_var(strata::style_var::item_spacing, 0.0f);
    if (ui.begin_window("##vr_hud_bar", card.min, {card.width(), bar_h},
                        strata::window_flags::placed | strata::window_flags::no_title_bar |
                            strata::window_flags::no_background | strata::window_flags::no_collapse)) {
        auto& dl = ui.draw();
        dl.rect_filled({card.min, {card.max.x, card.min.y + bar_h}}, pal.title_bar, rad);
        dl.rect_filled({{card.min.x, card.min.y + bar_h - rad}, {card.max.x, card.min.y + bar_h}}, pal.title_bar);
        dl.rect_filled({{card.min.x, card.min.y + bar_h - 1.0f}, {card.max.x, card.min.y + bar_h}}, pal.divider);

        const strata::color dot_col = snap.vrchat_muted ? pal.warning : (snap.mic_speaking ? pal.success : pal.accent);
        dl.circle_filled({card.min.x + 16.0f, card.min.y + bar_h * 0.5f}, 4.5f, dot_col);

        const auto& my_l = core::find_language(snap.my_language);
        const auto& tg_l = core::find_language(snap.target_language);

        Painter           p{ui, theme, fonts};
        const std::string left_lbl = std::format("VRC-RTT  ·  {} ↔ {}{}",
                                                 my_l.short_code, tg_l.short_code,
                                                 snap.vrchat_muted ? "  ·  Muted" : (snap.mic_speaking ? "  ·  Speaking" : ""));
        p.text_left({{card.min.x + 28.0f, card.min.y}, {card.max.x - 190.0f, card.min.y + bar_h}},
                    left_lbl, pal.text, fonts.bold);

        std::string badge;
        if (style.grabbing) {
            badge = "Moving Overlay";
        } else if (!style.hint_badge.empty()) {
            badge = std::string{style.hint_badge};
        } else if (!style.anchor_badge.empty()) {
            badge = std::string{style.anchor_badge};
        }

        if (!badge.empty()) {
            const float bw = std::clamp(static_cast<float>(badge.size()) * 7.5f + 22.0f, 76.0f, 180.0f);
            const strata::rect br{{card.max.x - bw - 10.0f, card.min.y + 6.0f},
                                  {card.max.x - 10.0f, card.min.y + bar_h - 6.0f}};
            const strata::color b_bg = style.grabbing
                ? pal.accent_soft
                : (style.grab_armed ? pal.warning.scaled_alpha(0.22f) : pal.card);
            const strata::color b_bd = style.grabbing
                ? pal.accent
                : (style.grab_armed ? pal.warning.scaled_alpha(0.75f) : pal.border);
            const strata::color b_tx = style.grabbing
                ? pal.accent_hover
                : (style.grab_armed ? pal.warning : pal.text_dim);
            dl.rect_filled(br, b_bg, 6.0f);
            dl.rect_outline(br, b_bd, 6.0f, 1.0f);
            p.text_center(br, badge, b_tx, fonts.caption);
        }
    }
    ui.end_window();
    ui.pop_var(2);

    // 2. Clipped scrollable feed inside the card
    const float feed_h = std::max(32.0f, card.height() - bar_h - 6.0f);
    ui.push_var(strata::style_var::padding, 12.0f);
    ui.push_var(strata::style_var::item_spacing, 6.0f);
    if (ui.begin_window("##vr_hud_feed", {card.min.x, card.min.y + bar_h}, {card.width(), feed_h},
                        strata::window_flags::placed | strata::window_flags::no_title_bar |
                            strata::window_flags::no_background | strata::window_flags::no_collapse)) {
        (void)draw_hud_feed_body(ui, theme, fonts, snap, style.font_delta, style.auto_scroll, last_sig, settle_frames);
    }
    ui.end_window();
    ui.pop_var(2);

    // 3. Crisp outer border (accent/warning highlight when grab-moving)
    {
        auto                fg  = ui.layer(strata::layer::foreground);
        const strata::color bdc = style.grabbing
            ? pal.accent_hover
            : (style.grab_armed ? pal.warning.scaled_alpha(0.85f) : pal.border.scaled_alpha(0.95f));
        const float bw = (style.grabbing || style.grab_armed) ? 2.0f : 1.5f;
        ui.draw().rect_outline(card, bdc, rad, bw);
    }
}

} // namespace vrctt::ui
