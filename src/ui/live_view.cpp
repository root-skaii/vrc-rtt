#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"
#include "ui/panel.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <vector>

namespace vrctt::ui {

using namespace strata;

void Shell::draw_live_view(Painter& p, const pipeline::PipelineSnapshot& snap, const rect& area)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();

    const bool  compact      = settings_.live_compact_mode;
    const bool  mic_missing  = settings_.mic_enabled && !snap.mic_asr_loaded;
    const bool  peer_missing = settings_.peer_enabled && !snap.peer_asr_loaded;
    const bool  need_setup   = (mic_missing || peer_missing || !snap.silero_loaded);
    const float setup_h      = (need_setup && !compact) ? 34.0f : 0.0f;
    const float ctrl_h     = ui.frame_height();
    const float strip_h    = compact ? 30.0f : 54.0f;
    const float top_pad    = tokens::space_md; // 10px top & bottom padding
    const float top_h      = top_pad * 2.0f
                           + (setup_h > 0.0f ? setup_h + tokens::space_sm : 0.0f)
                           + ctrl_h + tokens::space_sm
                           + strip_h + 2.0f;
    const float bot_h      = std::clamp(last_live_bottom_h_, 74.0f, 148.0f);

    const rect top_rect{area.min, {area.max.x, std::min(area.max.y, area.min.y + top_h)}};
    const rect bot_rect{{area.min.x, std::max(top_rect.max.y, area.max.y - bot_h)}, area.max};
    const rect feed_rect{{area.min.x, top_rect.max.y}, {area.max.x, bot_rect.min.y}};

    const auto& my_lang  = core::find_language(settings_.my_language);
    const auto& tgt_lang = core::find_language(settings_.target_language);

    // 1. STATIC TOP PANEL: Setup strip (optional) + Quick Language/Provider Bar + Dual Audio Strip (never scrolls!)
    {
        PanelScope top_panel{ui, "##live_top", top_rect, top_pad, tokens::space_sm};
        if (top_panel) {
            if (setup_h > 0.0f) {
                const item_result bar = ui.custom_item("##setup_bar", {0.0f, setup_h});
                const rect        box = bar.bounds;
                shape_style       st{};
                st.radius       = radii(tokens::radius_md);
                st.fill_top     = pal.card;
                st.fill_bottom  = pal.card;
                st.border       = (snap.whisper_loading || snap.active_downloads > 0)
                    ? pal.accent.scaled_alpha(0.55f)
                    : pal.warning.scaled_alpha(0.55f);
                st.border_width = 1.0f;
                p.dl().shape(box, st);

                const float btn_w = 98.0f;
                const float btn_h = 22.0f;
                const rect  btn_r{{box.max.x - btn_w - 8.0f, std::round(box.center().y - btn_h * 0.5f)},
                                  {box.max.x - 8.0f, std::round(box.center().y + btn_h * 0.5f)}};

                std::string msg;
                color       dot_c = pal.warning;
                if (snap.active_downloads > 0) {
                    msg   = "Downloading speech models in background...";
                    dot_c = pal.accent_hover;
                } else if (snap.whisper_loading) {
                    msg   = "Loading local speech recognition model...";
                    dot_c = pal.accent_hover;
                } else if (mic_missing && !peer_missing) {
                    msg = std::format("Mic S2T model ({}) is not installed - pick or download one in Models.",
                                      settings_.active_whisper_id);
                } else if (peer_missing && !mic_missing) {
                    msg = std::format("VRChat S2T model ({}) is not installed - pick or download one in Models.",
                                      settings_.effective_peer_asr_id());
                } else {
                    msg = std::format("Download Silero VAD + {} in Models to enable voice recognition.",
                                      coord_.sysinfo().recommended_whisper_id);
                }

                p.dl().circle_filled({box.min.x + 13.0f, box.center().y}, 3.5f, dot_c);
                p.text_left({{box.min.x + 24.0f, box.min.y}, {btn_r.min.x - 10.0f, box.max.y}},
                            msg, pal.text, fonts_.caption);

                const bool  hov = btn_r.contains(ui.mouse_pos());
                const color bbg = hov ? pal.accent_hover : pal.accent;
                p.dl().rect_filled(btn_r, bbg, tokens::radius_sm);
                p.text_center(btn_r, "Open Models", pal.on_accent, fonts_.caption);
                if (bar.pressed && hov) { tab_ = NavTab::models; }
            }

            // Quick Language Pair + Presets + Provider Bar
            {
                static constexpr std::string_view k_prov_short[] = {
                    "OpenCode",
                    "Qwen-MT",
                    "Qwen Chat",
                    "Google Free",
                    "Local GGUF",
                    "Custom API",
                    "DeepL",
                };
                const item_list prov_items{k_prov_short};
                int             prov_idx = std::clamp(static_cast<int>(settings_.primary_provider), 0, 6);

                const float avail_w      = ui.content_width();
                const bool  show_presets = (avail_w >= 650.0f);

                auto draw_lang_and_provider = [&] {
                    std::string picked_lang;
                    if (show_presets) {
                        if (auto r = ui.row({col_fixed(92.0f), col_fixed(36.0f), col_fixed(92.0f),
                                             col_weight(1.0f), col_fixed(122.0f), col_fixed(78.0f)},
                                            tokens::space_sm, valign::center)) {
                            if (draw_language_picker(p, "##live_my_l", settings_.my_language, picked_lang, false,
                                                     std::format("Your Microphone: {} ({}) · Click to search",
                                                                 my_lang.name, my_lang.native_name))) {
                                select_language_pair(picked_lang, settings_.target_language);
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::swap, "##swap_lang", button_variant::outline)) { swap_languages(); }
                            if (ui.item_hovered()) { ui.tooltip("Swap My Language <-> Target Language"); }
                            ui.row_next();
                            if (draw_language_picker(p, "##live_tg_l", settings_.target_language, picked_lang, false,
                                                     std::format("VRChat Target: {} ({}) · Click to search",
                                                                 tgt_lang.name, tgt_lang.native_name))) {
                                select_language_pair(settings_.my_language, picked_lang);
                            }
                            ui.row_next();

                            // Saved language pair presets with dual colored flags
                            const auto presets    = core::parse_language_presets(settings_.language_presets);
                            const int  max_pills  = avail_w >= 840.0f ? 4 : (avail_w >= 730.0f ? 3 : 2);
                            const int  show_count = std::min(static_cast<int>(presets.size()), max_pills);
                            if (auto ph = ui.hstack("##live_presets", {.gap = tokens::space_xs, .align_y = valign::center})) {
                                const float pill_h = ui.frame_height();
                                for (int i = 0; i < show_count; ++i) {
                                    const auto& pr  = presets[static_cast<std::size_t>(i)];
                                    const auto& a   = core::find_language(pr.my_lang);
                                    const auto& b   = core::find_language(pr.target_lang);
                                    const bool  act = (settings_.my_language == a.code && settings_.target_language == b.code);
                                    const item_result pres = ui.custom_item(std::format("##pr_{}", i), {56.0f, pill_h});
                                    const rect        pr_r = pres.bounds;
                                    const color       pbg  = act ? pal.accent_soft : (pres.hovered ? pal.hover : color{0, 0, 0, 0});
                                    if (pbg.a > 0) { p.dl().rect_filled(pr_r, pbg, tokens::radius_sm); }
                                    if (act) {
                                        p.dl().rect_outline(pr_r, pal.accent.scaled_alpha(0.65f), tokens::radius_sm, 1.0f);
                                    } else if (pres.hovered) {
                                        p.dl().rect_outline(pr_r, pal.border, tokens::radius_sm, 1.0f);
                                    }
                                    const float fy = std::round(pr_r.center().y - 5.5f);
                                    p.draw_flag(rect::from_size({pr_r.min.x + 6.0f, fy}, {17.0f, 11.0f}), a.code, 2.0f);
                                    p.draw_flag(rect::from_size({pr_r.max.x - 23.0f, fy}, {17.0f, 11.0f}), b.code, 2.0f);
                                    p.text_center({{pr_r.min.x + 23.0f, pr_r.min.y}, {pr_r.max.x - 23.0f, pr_r.max.y}},
                                                  "·", act ? pal.accent_hover : pal.text_faint, fonts_.caption);
                                    if (pres.hovered) {
                                        ui.tooltip(std::format("{} ↔ {} ({} ↔ {})",
                                                               a.short_code, b.short_code, a.name, b.name));
                                    }
                                    if (pres.pressed) {
                                        select_language_pair(a.code, b.code);
                                    }
                                }
                            }

                            ui.row_next();
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##live_prov", prov_idx, prov_items)) {
                                settings_.primary_provider = static_cast<core::TranslatorProvider>(std::clamp(prov_idx, 0, 6));
                                (void)settings_.save(core::paths::settings_file());
                                if (settings_.primary_provider == core::TranslatorProvider::local_llm) {
                                    coord_.prewarm_local_llm_async();
                                }
                            }
                            if (ui.item_hovered()) { ui.tooltip("Active Translation Provider"); }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::settings, "Setup", button_variant::subtle)) { tab_ = NavTab::providers; }
                            if (ui.item_hovered()) { ui.tooltip("Configure & Test Translation Providers (Ctrl+2)"); }
                        }
                    } else {
                        if (auto r = ui.row({col_weight(1.0f), col_fixed(36.0f), col_weight(1.0f), col_fixed(122.0f)},
                                            tokens::space_sm, valign::center)) {
                            if (draw_language_picker(p, "##live_my_l", settings_.my_language, picked_lang, true,
                                                     "Your Microphone Language (click to search)")) {
                                select_language_pair(picked_lang, settings_.target_language);
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::swap, "##swap_lang", button_variant::outline)) { swap_languages(); }
                            if (ui.item_hovered()) { ui.tooltip("Swap My Language <-> Target Language"); }
                            ui.row_next();
                            if (draw_language_picker(p, "##live_tg_l", settings_.target_language, picked_lang, true,
                                                     "Target VRChat Language (click to search)")) {
                                select_language_pair(settings_.my_language, picked_lang);
                            }
                            ui.row_next();
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##live_prov", prov_idx, prov_items)) {
                                settings_.primary_provider = static_cast<core::TranslatorProvider>(std::clamp(prov_idx, 0, 6));
                                (void)settings_.save(core::paths::settings_file());
                                if (settings_.primary_provider == core::TranslatorProvider::local_llm) {
                                    coord_.prewarm_local_llm_async();
                                }
                            }
                        }
                    }
                };
                draw_lang_and_provider();
            }

            // Dual Audio Source Cards (expanded) OR Slim Status Strip (Compact mode)
            if (auto row = ui.row({col_weight(1.0f), col_weight(1.0f)}, tokens::space_md)) {
                auto draw_source_card = [&](const char* id,
                                            std::string_view title,
                                            std::string_view status_line,
                                            float rms,
                                            bool speaking,
                                            bool active,
                                            bool blocked_warn,
                                            color accent_col,
                                            auto on_toggle) {
                    const item_result slot = ui.custom_item(id, {0.0f, strip_h});
                    const rect        box  = slot.bounds;
                    const float       glow = ui.animate(std::string{id} + "_g", speaking ? 1.0f : 0.0f, 14.0f);

                    shape_style st{};
                    st.radius       = radii(tokens::radius_md);
                    st.fill_top     = pal.card;
                    st.fill_bottom  = pal.card;
                    st.border       = glow > 0.05f ? lerp(pal.border, accent_col, glow * 0.7f) : pal.border;
                    st.border_width = 1.0f;
                    p.dl().shape(box, st);

                    p.dl().rect_filled({{box.min.x + 4.0f, box.min.y + 6.0f}, {box.min.x + 6.5f, box.max.y - 6.0f}},
                                       active ? accent_col : pal.border, 1.25f);

                    const float text_left_x  = box.min.x + 14.0f;
                    const float btn_w        = 60.0f;
                    const float btn_h        = compact ? 20.0f : 24.0f;
                    const float btn_right_x  = box.max.x - 8.0f;
                    const float text_right_x = btn_right_x - btn_w - 8.0f;

                    const float norm_lvl = std::clamp(std::sqrt(std::max(0.0f, rms)) * 2.2f, 0.0f, 1.0f);
                    const float anim_lvl = ui.animate(std::string{id} + "_lvl", norm_lvl, 20.0f);

                    if (compact) {
                        const rect head_r{{text_left_x, box.min.y + 2.0f}, {text_right_x, box.max.y - 6.0f}};
                        p.text_left(head_r, std::format("{} · {}", title, status_line),
                                    blocked_warn ? pal.warning : (active ? pal.text : pal.text_dim), fonts_.caption);

                        const float btn_top = std::round(box.center().y - btn_h * 0.5f);
                        const rect  btn_r{{btn_right_x - btn_w, btn_top}, {btn_right_x, btn_top + btn_h}};
                        const bool  hov  = btn_r.contains(ui.mouse_pos());
                        const color b_bg = active ? accent_col.scaled_alpha(hov ? 0.26f : 0.16f)
                                                  : (hov ? pal.hover : pal.raised);
                        p.dl().rect_filled(btn_r, b_bg, tokens::radius_sm);
                        p.dl().rect_outline(btn_r, active ? accent_col.scaled_alpha(0.50f) : pal.border, tokens::radius_sm, 1.0f);
                        p.text_center(btn_r, active ? "On" : "Muted", active ? accent_col : pal.text_dim, fonts_.caption);
                        if (slot.pressed && hov) { on_toggle(); }

                        const rect track{{text_left_x, box.max.y - 5.0f}, {text_right_x, box.max.y - 2.5f}};
                        p.dl().rect_filled(track, pal.raised, 1.25f);
                        if (anim_lvl > 0.01f && active) {
                            const rect fill{track.min, {track.min.x + track.width() * anim_lvl, track.max.y}};
                            p.dl().rect_filled(fill, speaking ? pal.success : accent_col, 1.25f);
                        }
                    } else {
                        const rect head_r{{text_left_x, box.min.y + 6.0f}, {text_right_x, box.min.y + 23.0f}};
                        p.text_left(head_r, title, active ? pal.text : pal.text_dim, fonts_.bold);

                        const rect sub_r{{text_left_x, box.min.y + 23.0f}, {text_right_x, box.min.y + 39.0f}};
                        p.text_left(sub_r, status_line, blocked_warn ? pal.warning : pal.text_dim, fonts_.caption);

                        const float btn_top = std::round((head_r.min.y + sub_r.max.y - btn_h) * 0.5f);
                        const rect  btn_r{{btn_right_x - btn_w, btn_top}, {btn_right_x, btn_top + btn_h}};
                        const bool  hov  = btn_r.contains(ui.mouse_pos());
                        const color b_bg = active ? accent_col.scaled_alpha(hov ? 0.26f : 0.16f)
                                                  : (hov ? pal.hover : pal.raised);
                        p.dl().rect_filled(btn_r, b_bg, tokens::radius_sm);
                        p.dl().rect_outline(btn_r, active ? accent_col.scaled_alpha(0.50f) : pal.border, tokens::radius_sm, 1.0f);
                        p.text_center(btn_r, active ? "Active" : "Muted", active ? accent_col : pal.text_dim, fonts_.caption);
                        if (slot.pressed && hov) { on_toggle(); }

                        const rect track{{text_left_x, box.max.y - 9.0f}, {btn_right_x, box.max.y - 6.0f}};
                        p.dl().rect_filled(track, pal.raised, 1.5f);
                        if (anim_lvl > 0.01f && active) {
                            const rect fill{track.min, {track.min.x + track.width() * anim_lvl, track.max.y}};
                            p.dl().rect_filled(fill, speaking ? pal.success : accent_col, 1.5f);
                        }
                    }
                };

                std::string mic_sub;
                bool        mic_warn = snap.vrchat_muted;
                if (!settings_.mic_enabled) {
                    mic_sub = "Off (Ctrl+M)";
                } else if (!snap.mic_asr_loaded) {
                    mic_sub  = snap.whisper_loading ? "Loading S2T model..." : "S2T model missing (Models)";
                    mic_warn = !snap.whisper_loading;
                } else if (snap.vrchat_muted) {
                    mic_sub = "Paused · Muted in VRChat";
                } else if (settings_.mic_mode == core::MicCaptureMode::push_to_talk) {
                    mic_sub = std::format("Hold [{}] to speak", chord_to_string(settings_.ptt_chord));
                } else if (settings_.mic_mode == core::MicCaptureMode::push_to_mute) {
                    mic_sub = std::format("Hold [{}] to mute", chord_to_string(settings_.ptt_chord));
                } else {
                    mic_sub = snap.mic_speaking ? "Listening..." : snap.mic_status;
                }

                draw_source_card("##mic_card",
                                 std::format("Mic ({} -> {})", my_lang.short_code, tgt_lang.short_code),
                                 mic_sub,
                                 snap.mic_rms,
                                 snap.mic_speaking,
                                 settings_.mic_enabled,
                                 mic_warn,
                                 pal.accent,
                                 [this] { toggle_mic(); });

                ui.row_next();

                std::string peer_sub;
                bool        peer_warn = false;
                if (!settings_.peer_enabled) {
                    peer_sub = "Off (Ctrl+L)";
                } else if (!snap.peer_asr_loaded) {
                    peer_sub  = snap.whisper_loading ? "Loading S2T model..." : "S2T model missing (Models)";
                    peer_warn = !snap.whisper_loading;
                } else if (snap.peer_process_loopback) {
                    peer_sub = snap.peer_speaking
                        ? std::format("Hearing · {}", snap.peer_status)
                        : std::format("Isolated · {}", snap.peer_status);
                } else {
                    peer_sub = snap.peer_status;
                }

                const bool peer_fallback_warn = peer_warn || (settings_.peer_enabled && !snap.peer_process_loopback
                    && (snap.peer_status.find("Speaker") != std::string::npos
                        || snap.peer_status.find("System Audio") != std::string::npos));

                draw_source_card("##peer_card",
                                 settings_.peer_auto_detect_lang
                                     ? std::format("VRChat (AUTO -> {})", my_lang.short_code)
                                     : std::format("VRChat ({} -> {})", tgt_lang.short_code, my_lang.short_code),
                                 peer_sub,
                                 snap.peer_rms,
                                 snap.peer_speaking,
                                 settings_.peer_enabled,
                                 peer_fallback_warn,
                                 pal.peer_accent,
                                 [this] { toggle_peer(); });
            }
        }
    }

    // 2. SINGLE SCROLLABLE CONVERSATION PANEL (the ONLY scrolling box on the Live tab!)
    if (feed_rect.height() >= 24.0f) {
        PanelScope feed{ui, "##conv_feed", feed_rect, tokens::space_lg, tokens::space_sm};
        if (feed) {
            std::size_t sig = snap.items.size() * 1315423911u;
            sig ^= snap.live_mic_partial.size() * 2654435761u;
            sig ^= snap.live_peer_partial.size() * 97531u;
            if (!snap.items.empty()) {
                sig ^= snap.items.back().id * 31u + snap.items.back().translated_text.size() * 17u;
            }
            if (sig != last_feed_sig_) {
                last_feed_sig_ = sig;
                if (settings_.live_auto_scroll) {
                    feed_settle_frames_ = 3;
                }
            }

            p.centered_column(tokens::max_readable_col, [&] {
                if (snap.items.empty() && snap.live_mic_partial.empty() && snap.live_peer_partial.empty()) {
                    ui.spacing(tokens::space_md);
                    if (auto welcome = ui.card("##welcome_card")) {
                        {
                            auto tf = ui.with_font(fonts_.title);
                            ui.text("Ready to Translate");
                        }
                        ui.text_wrapped_colored(
                            pal.text_dim,
                            std::format("Speak {} into your mic to send {} to VRChat, or hear people in VRChat translated to {}.",
                                        my_lang.name, tgt_lang.name, my_lang.name));
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            const std::string fb_str = settings_.fallback_provider == core::FallbackProvider::none
                                ? std::string{}
                                : std::format(" (Fallback: {})", core::fallback_display_name(settings_.fallback_provider));
                            ui.text_wrapped_colored(
                                pal.text_faint,
                                std::format("Provider: {}{}  ·  Chatbox: {}  ·  Audio: {}",
                                            core::provider_display_name(settings_.primary_provider),
                                            fb_str,
                                            settings_.chatbox_format == core::ChatboxFormat::target_only
                                                ? std::format("{} Only", tgt_lang.name)
                                                : std::format("{} + {}", tgt_lang.name, my_lang.name),
                                            settings_.target_process_name));
                        }
                        if (auto h = ui.hstack("##welcome_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (ui.button(std::format("Test {} -> {}", my_lang.short_code, tgt_lang.short_code),
                                          button_variant::outline)) {
                                coord_.submit_manual_text(std::string{my_lang.sample_phrase}, false);
                            }
                            if (ui.button(std::format("Test {} -> {}", tgt_lang.short_code, my_lang.short_code),
                                          button_variant::standard)) {
                                coord_.run_synthetic_test(core::UtteranceDirection::incoming,
                                                          std::string{tgt_lang.sample_phrase});
                            }
                            if (ui.button("Configure Providers", button_variant::subtle)) {
                                tab_ = NavTab::providers;
                            }
                        }
                    }
                } else {
                    ui.push_var(style_var::padding, 8.0f);
                    ui.push_var(style_var::item_spacing, 3.0f);
                    for (const auto& it : snap.items) {
                        const bool  mine     = (it.dir == core::UtteranceDirection::outgoing_ru_to_ja);
                        const bool  is_busy  = (it.engine_name == "Translating...");
                        const bool  is_err   = (it.engine_name == "Error" || it.translated_text.starts_with("[Error:"));
                        const color role_col = mine ? pal.accent : pal.peer_accent;

                        ui.push_id(it.id);
                        if (auto card = ui.card("##utt_card")) {
                            auto ind = ui.indent(5.0f);

                            ui.push_var(style_var::frame_padding_y, 2.0f);
                            ui.push_var(style_var::frame_padding_x, 6.0f);
                            auto draw_hdr_left = [&] {
                                if (auto hl = ui.hstack("##hdr_l", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                    {
                                        auto bf = ui.with_font(fonts_.bold);
                                        ui.text_colored(role_col, mine ? "You -> VRC" : "VRC -> You");
                                    }
                                    {
                                        auto sf = ui.with_font(fonts_.caption);
                                        ui.text_dim(log_buffer::clock_text(it.wall_ms));
                                        if (!is_busy && !it.engine_name.empty()) {
                                            if (it.translate_ms > 0.5) {
                                                ui.text_colored(pal.text_faint,
                                                                std::format("· {} {:.0f}ms", it.engine_name, it.translate_ms));
                                            } else {
                                                ui.text_colored(pal.text_faint, std::format("· {}", it.engine_name));
                                            }
                                        }
                                        if (it.osc_sent) {
                                            ui.text_colored(pal.success, "· Sent");
                                        }
                                    }
                                    if (is_busy) {
                                        ui.spinner(12.0f);
                                    }
                                }
                            };

                            if (mine) {
                                if (auto hdr = ui.row({col_weight(1.0f), col_fixed(42.0f), col_fixed(48.0f), col_fixed(58.0f)},
                                                      4.0f, valign::center)) {
                                    draw_hdr_left();
                                    ui.row_next();
                                    {
                                        auto sf = ui.with_font(fonts_.caption);
                                        ui.set_next_item_align(halign::stretch);
                                        if (ui.button("Edit", button_variant::subtle)) {
                                            compose_input_      = it.source_text;
                                            focus_compose_next_ = true;
                                        }
                                        if (ui.item_hovered()) { ui.tooltip("Load into composer to edit & re-translate"); }
                                    }
                                    ui.row_next();
                                    {
                                        auto sf = ui.with_font(fonts_.caption);
                                        ui.set_next_item_align(halign::stretch);
                                        if (ui.button("Copy", button_variant::standard)) {
                                            (void)ui.copy_text(it.translated_text);
                                            ui.toast("Copied", it.translated_text, toast_kind::info, 1.8f);
                                        }
                                    }
                                    ui.row_next();
                                    {
                                        auto sf = ui.with_font(fonts_.caption);
                                        ui.set_next_item_align(halign::stretch);
                                        if (ui.button("Resend", button_variant::standard)) {
                                            coord_.resend_to_osc(it.id);
                                        }
                                    }
                                }
                            } else {
                                if (auto hdr = ui.row({col_weight(1.0f), col_fixed(48.0f)}, 4.0f, valign::center)) {
                                    draw_hdr_left();
                                    ui.row_next();
                                    {
                                        auto sf = ui.with_font(fonts_.caption);
                                        ui.set_next_item_align(halign::stretch);
                                        if (ui.button("Copy", button_variant::standard)) {
                                            (void)ui.copy_text(it.translated_text);
                                            ui.toast("Copied", it.translated_text, toast_kind::info, 1.8f);
                                        }
                                    }
                                }
                            }
                            ui.pop_var(2);

                            {
                                auto lf  = ui.with_font(fonts_.large);
                                auto sel = ui.selectable_text();
                                ui.text_wrapped_colored(is_err ? pal.danger : pal.text, it.translated_text);
                            }

                            if (is_err) {
                                auto sf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(pal.text_dim,
                                                        "Verify your API key, switch to Google Free, or configure a fallback in Engines.");
                                if (ui.button("Open Engines", button_variant::outline)) {
                                    tab_ = NavTab::providers;
                                }
                            }

                            {
                                auto sf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(pal.text_dim, it.source_text);
                                if (!it.reading_or_check.empty()) {
                                    ui.text_wrapped_colored(pal.text_faint, it.reading_or_check);
                                }
                            }
                        }

                        const rect card_r = ui.item_rect();
                        p.dl().rect_filled({{card_r.min.x + 4.0f, card_r.min.y + 7.0f},
                                            {card_r.min.x + 6.5f, card_r.max.y - 7.0f}},
                                           mine ? pal.accent : pal.peer_accent, 1.25f);

                        ui.pop_id();
                    }

                    if (!snap.live_peer_partial.empty()) {
                        if (auto c = ui.card("##live_peer_partial")) {
                            auto ind = ui.indent(5.0f);
                            if (auto h = ui.hstack("##lp_hdr", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                ui.spinner(12.0f, pal.peer_accent);
                                auto sf = ui.with_font(fonts_.caption);
                                ui.text_colored(pal.peer_accent, "Hearing VRChat...");
                            }
                            ui.text_wrapped_colored(pal.text, snap.live_peer_partial);
                        }
                        const rect r = ui.item_rect();
                        p.dl().rect_filled({{r.min.x + 4.0f, r.min.y + 7.0f},
                                            {r.min.x + 6.5f, r.max.y - 7.0f}},
                                           pal.peer_accent, 1.25f);
                    }
                    if (!snap.live_mic_partial.empty()) {
                        if (auto c = ui.card("##live_mic_partial")) {
                            auto ind = ui.indent(5.0f);
                            if (auto h = ui.hstack("##lm_hdr", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                ui.spinner(12.0f, pal.accent);
                                auto sf = ui.with_font(fonts_.caption);
                                ui.text_colored(pal.accent_hover, "Hearing you...");
                            }
                            ui.text_wrapped_colored(pal.text, snap.live_mic_partial);
                        }
                        const rect r = ui.item_rect();
                        p.dl().rect_filled({{r.min.x + 4.0f, r.min.y + 7.0f},
                                            {r.min.x + 6.5f, r.max.y - 7.0f}},
                                           pal.accent, 1.25f);
                    }
                    ui.pop_var(2);
                }
            });

            // Stick to true bottom whenever Auto-scroll is enabled (Strata clamps 1e9f to exact max_scroll)
            if (settings_.live_auto_scroll) {
                ui.set_scroll_y(1.0e9f);
                if (feed_settle_frames_ > 0) {
                    --feed_settle_frames_;
                    ui.invalidate();
                }
            }
        }
    }

    // 3. STATIC BOTTOM PANEL: Composer + Clean Secondary Toolbar (pinned, never scrolls!)
    {
        PanelScope bot_panel{ui, "##live_bottom", bot_rect, tokens::space_md, tokens::space_sm};
        if (bot_panel) {
            p.dl().rect_filled(bot_rect, pal.window);
            p.dl().rect_filled({bot_rect.min, {bot_rect.max.x, bot_rect.min.y + 1.0f}}, pal.divider);

            const float start_y = bot_rect.min.y + tokens::space_md;
            if (auto row = ui.row({col_weight(1.0f), col_fixed(84.0f)}, tokens::space_sm)) {
                if (focus_compose_next_) {
                    ui.request_text_focus("##compose");
                    focus_compose_next_ = false;
                }
                ui.set_next_item_width(-1.0f);
                const std::string ph = settings_.voice_typing_mode
                    ? std::format("Voice Typing ON: speak {} or type, then press Enter to send...", my_lang.name)
                    : std::format("Type {} to translate & send, or {} directly...", my_lang.name, tgt_lang.name);
                (void)ui.input_text("##compose", compose_input_, ph, input_flags::clear_button);
                const bool enter_submit = ui.item_focused() && ui.input_submitted();
                ui.row_next();
                ui.set_next_item_align(halign::stretch);
                const bool btn_submit = p.icon_btn(glyph::send, "Send", button_variant::primary);
                if ((enter_submit || btn_submit) && !core::text::trim(compose_input_).empty()) {
                    coord_.submit_manual_text(compose_input_, true);
                    compose_input_.clear();
                    if (settings_.live_auto_scroll) { feed_settle_frames_ = 3; }
                    focus_compose_next_ = true;
                }
            }

            if (auto h = ui.hstack("##live_footer", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                const bool tgt_is_ja = (tgt_lang.code == "ja");
                int        tone_idx  = static_cast<int>(settings_.tone);
                ui.set_next_item_width(std::min(212.0f, ui.content_width()));
                if (ui.segmented("##tone_seg", {"Casual", "Polite", "Match", tgt_is_ja ? "Easy JA" : "Simple"}, tone_idx)) {
                    settings_.tone = static_cast<core::TonePreset>(tone_idx);
                    settings_.save_current_pair_profile();
                    (void)settings_.save(core::paths::settings_file());
                }
                if (ui.item_hovered()) {
                    ui.tooltip(tgt_is_ja
                        ? "Output tone: Casual (plain), Polite (desu/masu), Match, or Easy JA (simpler everyday Japanese)"
                        : "Output tone: Casual (natural spoken), Polite (courteous), Match speaker, or Simple (clear everyday phrasing)");
                }

                int fmt_idx = static_cast<int>(settings_.chatbox_format);
                const std::string fmt_only = std::format("{} Only", tgt_lang.short_code);
                const std::string fmt_both = std::format("{} + {}", tgt_lang.short_code, my_lang.short_code);
                ui.set_next_item_width(std::min(122.0f, ui.content_width()));
                if (ui.segmented("##fmt_seg", {fmt_only, fmt_both}, fmt_idx)) {
                    settings_.chatbox_format = static_cast<core::ChatboxFormat>(fmt_idx);
                    settings_.save_current_pair_profile();
                    (void)settings_.save(core::paths::settings_file());
                }

                if (ui.toggle("OSC", settings_.osc_enabled)) {
                    (void)settings_.save(core::paths::settings_file());
                }
                if (ui.item_hovered()) { ui.tooltip("Send translations to VRChat Chatbox via OSC"); }

                if (ui.toggle("Review", settings_.voice_typing_mode)) {
                    (void)settings_.save(core::paths::settings_file());
                }
                if (ui.item_hovered()) {
                    ui.tooltip("Voice Typing Mode: Mic dictation fills the text box so you can edit before sending");
                }

                if (settings_.tts_provider != 0 &&
                    (settings_.tts_direction == 1 || settings_.tts_direction == 2)) {
                    const char* lbl = settings_.tts_mic_passthrough ? "TTS: Off" : "TTS: On";
                    if (ui.button(lbl, settings_.tts_mic_passthrough ? button_variant::outline : button_variant::primary)) {
                        coord_.toggle_tts_passthrough();
                    }
                    if (ui.item_hovered()) {
                        ui.tooltip("Toggle outgoing voice TTS vs raw Mic Passthrough");
                    }
                }

                if (ui.toggle("Auto-scroll", settings_.live_auto_scroll)) {
                    if (settings_.live_auto_scroll) { feed_settle_frames_ = 3; }
                    (void)settings_.save(core::paths::settings_file());
                }
                if (ui.item_hovered()) { ui.tooltip("Automatically stick to the newest translation at the bottom"); }

                if (ui.button("Clear Box", button_variant::subtle)) {
                    coord_.clear_chatbox();
                }
                if (ui.button("Clear Feed", button_variant::subtle)) {
                    coord_.clear_history();
                    feed_settle_frames_ = 2;
                }

                if (settings_.recorder_ring_enabled) {
                    if (ui.button("Save Clip", button_variant::outline)) {
                        if (coord_.save_recorder_incident_clip({})) {
                            ui.toast("Saved Incident Clip",
                                     "Last raw audio + VAD telemetry saved locally",
                                     toast_kind::success, 2.8f);
                        } else {
                            ui.toast("No Audio Buffered Yet",
                                     "Wait a moment for VRChat audio to enter the ring buffer",
                                     toast_kind::warning, 2.8f);
                        }
                    }
                    if (ui.item_hovered()) {
                        ui.tooltip(std::format("Save last {}s of raw local audio + diagnostics ({})",
                                               settings_.recorder_ring_seconds,
                                               chord_to_string(settings_.recorder_clip_chord)));
                    }
                }
            }

            const float content_h = ui.item_rect().max.y - start_y;
            if (content_h > 40.0f) {
                last_live_bottom_h_ = std::ceil(content_h + tokens::space_md * 2.0f) + 2.0f;
            }
        }
    }
}

} // namespace vrctt::ui
