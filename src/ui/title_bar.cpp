#include "ui/title_bar.hpp"

#include "core/languages.hpp"
#include "ui/panel.hpp"

#include <format>

namespace vrctt::ui {

using namespace strata;

platform::HitZone TitleBar::hit_test(vec2 pt) const
{
    if (max_.contains(pt)) { return platform::HitZone::maximize_button; }
    if (!area_.contains(pt) || quick_bar_.contains(pt) || min_.contains(pt) || close_.contains(pt)) {
        return platform::HitZone::client;
    }
    return platform::HitZone::caption;
}

void TitleBar::frame(Painter& p,
                     platform::Window& win,
                     const core::Settings& settings,
                     const pipeline::PipelineSnapshot& snap,
                     const rect& area,
                     const TitleBarActions& actions)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();
    const Metrics& m   = p.metrics();
    area_              = area;

    PanelScope panel{ui, "##titlebar", area};
    p.dl().rect_filled(area, pal.title_bar);
    p.dl().rect_filled({{area.min.x, area.max.y - 1.0f}, area.max}, pal.divider);

    const float h   = area.height();
    const float btn = m.caption_btn;

    // Right-side layout coordinates (computed first so left status pill never collides on narrow windows)
    const float cmp_btn_w = 68.0f;
    const float hud_btn_w = 74.0f;
    const float q_gap     = 6.0f;
    const float bx        = area.max.x - btn * 3.0f;
    const float hud_x0    = bx - hud_btn_w - 8.0f;
    const float cmp_x0    = hud_x0 - cmp_btn_w - q_gap;
    quick_bar_            = {{cmp_x0, area.min.y}, {hud_x0 + hud_btn_w, area.max.y}};

    // Left brand mark + title + status pill (draggable caption area)
    const rect brand_icon = rect::from_size({area.min.x + 12.0f, std::round(area.min.y + (h - 20.0f) * 0.5f)}, {20.0f, 20.0f});
    p.dl().rect_filled(brand_icon, pal.accent_soft, tokens::radius_sm);
    p.glyph_center(brand_icon, glyph::translate, pal.accent, p.fonts().tile);

    const float brand_x   = brand_icon.max.x + 7.0f;
    const float brand_w   = std::ceil(p.measure(p.fonts().bold, "VRC-RTT").x) + 4.0f;
    const rect  brand_txt{{brand_x, area.min.y}, {brand_x + brand_w, area.max.y}};
    p.text_left(brand_txt, "VRC-RTT", pal.text, p.fonts().bold);

    // Status pill (concise high-level state with active language pair & provider)
    const auto& my_l  = core::find_language(settings.my_language);
    const auto& tgt_l = core::find_language(settings.target_language);
    std::string status_str;
    color       dot_col = pal.accent;
    if (snap.active_downloads > 0) {
        status_str = snap.active_downloads == 1
            ? "Downloading 1 model..."
            : std::format("Downloading {} models...", snap.active_downloads);
        dot_col = pal.accent_hover;
    } else if (snap.whisper_loading) {
        status_str = "Loading Speech Model...";
        dot_col    = pal.accent_hover;
    } else if (snap.tts_sidecar_starting) {
        status_str = !snap.tts_sidecar_status.empty() ? snap.tts_sidecar_status : "Starting TTS Sidecar...";
        dot_col    = pal.accent_hover;
    } else if (snap.tts_local_loading) {
        status_str = "Loading TTS Voice Model...";
        dot_col    = pal.accent_hover;
    } else if (snap.tts_synthesizing) {
        status_str = std::format("Synthesizing ({})...", snap.tts_backend_label);
        dot_col    = pal.accent_hover;
    } else if ((settings.mic_enabled && !snap.mic_asr_loaded) || (settings.peer_enabled && !snap.peer_asr_loaded)) {
        status_str = std::format("{} ↔ {} · S2T Missing", my_l.short_code, tgt_l.short_code);
        dot_col    = pal.warning;
    } else if (snap.vrchat_muted) {
        status_str = "VRChat Muted";
        dot_col    = pal.warning;
    } else if (snap.mic_speaking || snap.peer_speaking) {
        status_str = snap.mic_speaking ? std::format("Listening {}", my_l.short_code) : "Hearing VRChat";
        dot_col    = pal.success;
    } else if (settings.peer_enabled && !snap.peer_process_loopback && settings.prefer_vrchat_process_loopback) {
        status_str = std::format("{} ↔ {} · {} · Waiting for VRChat",
                                 my_l.short_code, tgt_l.short_code,
                                 core::provider_short_name(settings.primary_provider));
        dot_col    = pal.accent;
    } else {
        status_str = std::format("{} ↔ {} · {} · {}",
                                 my_l.short_code, tgt_l.short_code,
                                 snap.asr_backend_label,
                                 core::provider_short_name(settings.primary_provider));
        dot_col    = pal.success;
    }

    const float pill_x     = brand_txt.max.x + 10.0f;
    const float pill_max_w = std::max(0.0f, cmp_x0 - pill_x - 10.0f);
    if (pill_max_w >= 64.0f) {
        const bool  show_flags = (pill_max_w >= 130.0f);
        const float flags_w    = show_flags ? 34.0f : 0.0f;
        const vec2  st_sz      = p.measure(p.fonts().caption, status_str);
        const float pill_w     = std::min(st_sz.x + 26.0f + flags_w, pill_max_w);
        const rect  pill_box   = rect::from_size({pill_x, std::round(area.min.y + (h - 20.0f) * 0.5f)}, {pill_w, 20.0f});
        p.dl().rect_filled(pill_box, pal.card, 10.0f);
        p.dl().rect_outline(pill_box, pal.divider, 10.0f, 1.0f);
        p.dl().circle_filled({pill_box.min.x + 9.0f, pill_box.center().y}, 3.0f, dot_col);
        float text_x0 = pill_box.min.x + 17.0f;
        if (show_flags) {
            const float fy = std::round(pill_box.center().y - 4.5f);
            p.draw_flag(rect::from_size({text_x0, fy}, {14.0f, 9.0f}), my_l.code, 1.5f);
            p.draw_flag(rect::from_size({text_x0 + 16.0f, fy}, {14.0f, 9.0f}), tgt_l.code, 1.5f);
            text_x0 += flags_w;
        }
        p.text_left({{text_x0, pill_box.min.y}, {pill_box.max.x - 8.0f, pill_box.max.y}},
                    status_str, pal.text_dim, p.fonts().caption);
    }

    // Place right-side controls at exact coordinates via same_line(offset) (zero dummy spacer items)
    ui.spacing(0.0f);
    ui.same_line(std::max(0.0f, cmp_x0 - area.min.x));
    {
        const item_result res  = ui.custom_item("##qt_compact", {cmp_btn_w, h});
        const rect        pill = rect::from_size({res.bounds.min.x, std::round(area.min.y + (h - 22.0f) * 0.5f)},
                                                 {cmp_btn_w, 22.0f});
        const color       bg   = settings.live_compact_mode ? pal.accent_soft : (res.hovered ? pal.hover : pal.card);
        p.dl().rect_filled(pill, bg, tokens::radius_sm);
        p.dl().rect_outline(pill, settings.live_compact_mode ? pal.accent.scaled_alpha(0.55f) : pal.border,
                            tokens::radius_sm, 1.0f);
        p.text_center(pill, "Compact",
                      settings.live_compact_mode ? pal.accent_hover : (res.hovered ? pal.text : pal.text_dim),
                      p.fonts().caption);
        if (res.hovered) { ui.tooltip("Toggle Compact Live Header to maximize conversation space"); }
        if (res.pressed && actions.on_toggle_compact) {
            actions.on_toggle_compact();
        }
    }

    ui.same_line(std::max(0.0f, hud_x0 - area.min.x));
    {
        const item_result res = ui.custom_item("##qt_hud", {hud_btn_w, h});
        const rect        pill = rect::from_size({res.bounds.min.x, std::round(area.min.y + (h - 22.0f) * 0.5f)},
                                                 {hud_btn_w, 22.0f});
        const color bg = settings.show_hud ? pal.accent_soft : (res.hovered ? pal.hover : pal.card);
        p.dl().rect_filled(pill, bg, tokens::radius_sm);
        p.dl().rect_outline(pill, settings.show_hud ? pal.accent.scaled_alpha(0.55f) : pal.border, tokens::radius_sm, 1.0f);
        p.text_center(pill, settings.show_hud ? "HUD On" : "Mini-HUD",
                      settings.show_hud ? pal.accent_hover : (res.hovered ? pal.text : pal.text_dim),
                      p.fonts().caption);
        if (res.hovered) { ui.tooltip("Toggle Always-on-Top Mini-HUD (Ctrl+H · Ctrl+Shift+H click-through)"); }
        if (res.pressed && actions.on_toggle_hud) {
            actions.on_toggle_hud();
        }
    }

    // Standard Win32 frameless Min / Max / Close caption buttons (hitboxes and draw rects guaranteed identical)
    ui.same_line(std::max(0.0f, bx - area.min.x));
    const item_result rmin   = ui.custom_item("##tb_min", {btn, h});
    ui.same_line(std::max(0.0f, bx + btn - area.min.x));
    const item_result rmax   = ui.custom_item("##tb_max", {btn, h});
    ui.same_line(std::max(0.0f, bx + btn * 2.0f - area.min.x));
    const item_result rclose = ui.custom_item("##tb_close", {btn, h});

    min_   = rmin.bounds;
    max_   = rmax.bounds;
    close_ = rclose.bounds;

    const bool max_hot = win.maximize_hovered();
    if (rmin.hovered) { p.dl().rect_filled(min_, rmin.held ? pal.pressed : pal.hover); }
    if (max_hot) { p.dl().rect_filled(max_, win.maximize_pressed() ? pal.pressed : pal.hover); }
    if (rclose.hovered) { p.dl().rect_filled(close_, pal.close_hover); }

    p.glyph_center(min_, glyph::minimize, pal.text, p.fonts().tile);
    p.glyph_center(max_, win.maximized() ? glyph::restore : glyph::maximize, pal.text, p.fonts().tile);
    p.glyph_center(close_, glyph::window_x, rclose.hovered ? color{255, 255, 255, 255} : pal.text, p.fonts().tile);

    if (rmin.pressed) { win.minimize(); }
    if (rclose.pressed) { win.request_close(); }
}

} // namespace vrctt::ui
