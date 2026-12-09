#include "core/env.hpp"
#include "core/glossary.hpp"
#include "core/models.hpp"
#include "core/settings.hpp"
#include "pipeline/coordinator.hpp"
#include "platform/hud_window.hpp"
#include "platform/vr_overlay.hpp"
#include "platform/window.hpp"
#include "strata/themes.hpp"
#include "ui/fonts.hpp"
#include "ui/shell.hpp"
#include "ui/theme.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_failed = 0;

#define CHECK_MSG(cond, msg)                                                                          \
    do {                                                                                              \
        if (!(cond)) {                                                                                \
            std::fprintf(stderr, "UI LINT FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg));            \
            ++g_failed;                                                                               \
        }                                                                                             \
    } while (false)

strata::color strata_contrast_fg_for(strata::color bg) noexcept
{
    const auto lin = [](strata::u8 c) {
        const float x = static_cast<float>(c) / 255.0f;
        return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
    };
    const float lum = 0.2126f * lin(bg.r) + 0.7152f * lin(bg.g) + 0.0722f * lin(bg.b);
    return lum > 0.34f ? strata::color{16, 20, 28, 255} : strata::color{255, 255, 255, 255};
}

void lint_theme_palette()
{
    using namespace strata::themes;
    vrctt::ui::Theme theme;
    const auto&      s   = theme.style();
    const auto&      pal = theme.pal();

    const auto issues = check_contrast(s);
    for (const auto& is : issues) {
        std::fprintf(stderr, "UI LINT CONTRAST: %.*s ratio=%.2f required=%.2f\n",
                     static_cast<int>(is.pair.size()), is.pair.data(), is.ratio, is.required);
        ++g_failed;
    }

    // Eye-comfort bounds: readable contrast without harsh pitch-black / pure-white glare
    const float cr_text_win  = contrast_ratio(pal.text, pal.window);
    const float cr_text_card = contrast_ratio(pal.text, pal.card);
    const float cr_dim_card  = contrast_ratio(pal.text_dim, pal.card);
    const float cr_faint_crd = contrast_ratio(pal.text_faint, pal.card);
    const float cr_accent    = contrast_ratio(pal.accent, pal.surface);
    const float cr_peer      = contrast_ratio(pal.peer_accent, pal.surface);
    const float cr_pri_btn   = contrast_ratio(strata_contrast_fg_for(s.accent), s.accent);
    const float cr_dng_btn   = contrast_ratio(strata_contrast_fg_for(s.error), s.error);
    const float cr_cls_btn   = contrast_ratio(strata::color{255, 255, 255, 255}, pal.close_hover);

    const float lc_text_surf = std::abs(apca_contrast(pal.text, pal.surface));
    const float lc_acc_surf  = std::abs(apca_contrast(pal.accent, pal.surface));

    CHECK_MSG(cr_text_win >= 9.0f && cr_text_win <= 15.5f, "text on window should be comfortable (9..15.5:1)");
    CHECK_MSG(cr_text_card >= 8.0f, "text on card contrast >= 8:1");
    CHECK_MSG(cr_dim_card >= 4.5f, "dim text on card contrast >= 4.5:1");
    CHECK_MSG(cr_faint_crd >= 4.0f, "faint text on card contrast >= 4.0:1");
    CHECK_MSG(cr_accent >= 4.5f, "accent on surface contrast >= 4.5:1");
    CHECK_MSG(cr_peer >= 4.5f, "peer_accent on surface contrast >= 4.5:1");
    CHECK_MSG(cr_pri_btn >= 4.5f, "primary button label contrast >= 4.5:1");
    CHECK_MSG(cr_dng_btn >= 4.5f, "danger button label contrast >= 4.5:1");
    CHECK_MSG(cr_cls_btn >= 4.5f, "close button hover X contrast >= 4.5:1");
    CHECK_MSG(lc_text_surf >= 70.0f, "text on surface APCA |Lc| >= 70");
    CHECK_MSG(lc_acc_surf >= 45.0f, "accent on surface APCA |Lc| >= 45");
}

void lint_shell_layouts()
{
    vrctt::ui::Theme theme;
    auto             created = vrctt::ui::create_context(theme.style(), 1.0f);
    CHECK_MSG(created.has_value(), "failed to create headless strata context");
    if (!created) { return; }

    strata::context ui{std::move(*created)};
    ui.set_semantics_enabled(true);

    std::vector<std::string> diags;
    ui.set_diagnostics({
        .report = [](void* user, const strata::diagnostic& d) noexcept {
            auto* out = static_cast<std::vector<std::string>*>(user);
            out->emplace_back(d.message);
        },
        .user = &diags,
    });

    vrctt::core::Settings        settings;
    settings.use_custom_prompt   = true;
    vrctt::core::EnvConfig       env;
    vrctt::core::Glossary        glossary = vrctt::core::Glossary::defaults();
    glossary.entries.push_back({"", "", "Discord", "Discord", false, false, true});
    glossary.entries.push_back({"ru", "ja", "Мир", "ワールド", true, false, true});
    vrctt::core::ModelManager    models;
    vrctt::pipeline::Coordinator coord{settings, env, glossary, models};
    // Stress-test 80 messages to ensure Strata child/card capacities NEVER overflow and sticky auto-scroll reaches bottom
    for (int i = 0; i < 80; ++i) {
        coord.submit_manual_text("こんにちは、テスト " + std::to_string(i + 1) + " です！", true);
    }
    vrctt::platform::Window      win;
    vrctt::platform::HudWindow   hud;
    vrctt::ui::Shell             shell{win, hud, theme, settings, env, glossary, models, coord};

    struct Scenario {
        const char*       name;
        vrctt::ui::NavTab tab;
        int               subtab;
    };
    const Scenario scenarios[] = {
        {"Live", vrctt::ui::NavTab::live, 0},
        {"Providers", vrctt::ui::NavTab::providers, 0},
        {"Models", vrctt::ui::NavTab::models, 0},
        {"Diagnostics/Telemetry", vrctt::ui::NavTab::diagnostics, 0},
        {"Diagnostics/Recorder", vrctt::ui::NavTab::diagnostics, 1},
        {"Settings/Audio", vrctt::ui::NavTab::settings, 0},
        {"Settings/Translation", vrctt::ui::NavTab::settings, 1},
        {"Settings/Glossary", vrctt::ui::NavTab::settings, 2},
    };

    const strata::vec2 sizes[] = {
        {760.0f, 480.0f},
        {960.0f, 620.0f},
        {1600.0f, 900.0f},
    };

    for (const strata::vec2 sz : sizes) {
        for (const auto& sc : scenarios) {
            shell.set_tab(sc.tab);
            if (sc.tab == vrctt::ui::NavTab::diagnostics) {
                shell.set_diag_subtab(sc.subtab);
            } else {
                shell.set_settings_subtab(sc.subtab);
            }
            diags.clear();

            // Pump 4 frames so card/row/hstack/footer height caches converge
            for (int f = 0; f < 4; ++f) {
                strata::input_state in{};
                in.display_size = sz;
                in.delta_time   = 1.0f / 60.0f;
                ui.begin_frame(in);
                shell.frame(ui);
                ui.end_frame();
            }

            const auto& st = ui.stats();
            if (!diags.empty()) {
                for (const auto& d : diags) {
                    std::fprintf(stderr, "UI LINT DIAG [%s @ %.0fx%.0f]: %s\n", sc.name, sz.x, sz.y, d.c_str());
                    ++g_failed;
                }
            }
            if (st.draw_overflow || st.clip_overflows || st.alpha_overflows || st.id_collisions || st.limits_hit) {
                std::fprintf(stderr, "UI LINT STATS [%s @ %.0fx%.0f]: draw=%u clip=%u alpha=%u id_col=%u limits=%u\n",
                             sc.name, sz.x, sz.y, st.draw_overflow, st.clip_overflows, st.alpha_overflows,
                             st.id_collisions, st.limits_hit);
                ++g_failed;
            }

            const auto audit = ui.audit_ui();
            for (const auto& is : audit) {
                std::fprintf(stderr, "UI LINT AUDIT [%s @ %.0fx%.0f] (%.*s): %s\n",
                             sc.name, sz.x, sz.y,
                             static_cast<int>(is.kind.size()), is.kind.data(), is.detail.c_str());
                ++g_failed;
            }

            // Verify every visible interactive widget stays inside the viewport
            for (const auto& node : ui.semantic_tree()) {
                if (node.role == strata::semantic_role::window) { continue; }
                if (strata::has_semantic_flag(node.flags, strata::semantic_flags::clipped)) { continue; }
                if (node.bounds.min.x < -1.0f || node.bounds.min.y < -1.0f ||
                    node.bounds.max.x > sz.x + 1.0f || node.bounds.max.y > sz.y + 1.0f) {
                    std::fprintf(stderr, "UI LINT BOUNDS [%s @ %.0fx%.0f]: '%.*s' [%.1f,%.1f .. %.1f,%.1f] exceeds %.0fx%.0f\n",
                                 sc.name, sz.x, sz.y,
                                 static_cast<int>(node.name().size()), node.name().data(),
                                 node.bounds.min.x, node.bounds.min.y, node.bounds.max.x, node.bounds.max.y,
                                 sz.x, sz.y);
                    ++g_failed;
                }
            }

            // Verify TitleBar caption hit-testing aligns cleanly with exact button geometry
            const float tb_y = theme.metrics().title_bar * 0.5f;
            const float btn  = theme.metrics().caption_btn;
            CHECK_MSG(shell.hit_test({200.0f, tb_y}) == vrctt::platform::HitZone::caption, "titlebar middle is caption");
            CHECK_MSG(shell.hit_test({sz.x - btn * 2.5f, tb_y}) == vrctt::platform::HitZone::client, "min button is client");
            CHECK_MSG(shell.hit_test({sz.x - btn * 1.5f, tb_y}) == vrctt::platform::HitZone::maximize_button, "max button is maximize_button");
            CHECK_MSG(shell.hit_test({sz.x - btn * 0.5f, tb_y}) == vrctt::platform::HitZone::client, "close button is client");

            // Verify right-edge alignment of stretched action buttons on Live and Glossary tabs
            // AND verify static Live top/bottom panels NEVER spawn unwanted scrollbars!
            if (sc.tab == vrctt::ui::NavTab::live) {
                const auto* send_btn = ui.find_semantic("Send", strata::semantic_role::button);
                CHECK_MSG(send_btn != nullptr, "Send button present on Live tab");
                if (send_btn) {
                    CHECK_MSG(std::abs(send_btn->bounds.width() - 84.0f) <= 1.5f, "Send button fills its 84px column");
                    if (std::abs(send_btn->bounds.max.x - (sz.x - vrctt::ui::tokens::space_md)) > 1.5f) {
                        std::fprintf(stderr, "UI LINT DEBUG [Live @ %.0fx%.0f]: Send bounds=[%.1f, %.1f .. %.1f, %.1f] expected max.x=%.1f\n",
                                     sz.x, sz.y, send_btn->bounds.min.x, send_btn->bounds.min.y,
                                     send_btn->bounds.max.x, send_btn->bounds.max.y,
                                     sz.x - vrctt::ui::tokens::space_md);
                        ++g_failed;
                    }
                }
                // Verify Auto-scroll toggle is present and Copy/Resend buttons align identically across cards
                CHECK_MSG(ui.find_semantic("Auto-scroll", strata::semantic_role::toggle) != nullptr,
                          "Auto-scroll toggle present on Live tab");
                CHECK_MSG(ui.find_semantic("Latest", strata::semantic_role::button) == nullptr,
                          "Legacy Latest button removed");
                float first_copy_x   = -1.0f;
                float first_resend_x = -1.0f;
                for (const auto& n : ui.semantic_tree()) {
                    if (n.role == strata::semantic_role::button && !strata::has_semantic_flag(n.flags, strata::semantic_flags::clipped)) {
                        if (n.name() == "Copy") {
                            if (first_copy_x < 0.0f) { first_copy_x = n.bounds.max.x; }
                            else { CHECK_MSG(std::abs(n.bounds.max.x - first_copy_x) <= 0.5f, "All Copy buttons align identically"); }
                        } else if (n.name() == "Resend") {
                            if (first_resend_x < 0.0f) { first_resend_x = n.bounds.max.x; }
                            else { CHECK_MSG(std::abs(n.bounds.max.x - first_resend_x) <= 0.5f, "All Resend buttons align identically"); }
                        }
                    }
                    if (n.role == strata::semantic_role::custom && n.bounds.min.y > theme.metrics().title_bar &&
                        n.bounds.min.y < theme.metrics().title_bar + 120.0f &&
                        n.bounds.width() < 14.0f && n.bounds.max.x > sz.x - 16.0f) {
                        std::fprintf(stderr, "UI LINT SCROLLBAR [Live top @ %.0fx%.0f]: unexpected scrollbar [%.1f,%.1f .. %.1f,%.1f]\n",
                                     sz.x, sz.y, n.bounds.min.x, n.bounds.min.y, n.bounds.max.x, n.bounds.max.y);
                        ++g_failed;
                    }
                }
            } else if (sc.tab == vrctt::ui::NavTab::providers) {
                const auto* test_active = ui.find_semantic("Test Active", strata::semantic_role::button);
                const auto* use_qwen_mt = ui.find_semantic("Use Qwen-MT", strata::semantic_role::button);
                const auto* use_google  = ui.find_semantic("Use Google", strata::semantic_role::button);
                const auto* refresh_oc  = ui.find_semantic("Refresh Models", strata::semantic_role::button);
                CHECK_MSG(test_active != nullptr, "Providers tab shows Test Active button");
                CHECK_MSG(use_qwen_mt != nullptr, "Providers tab shows Alibaba Qwen-MT preset");
                CHECK_MSG(use_google != nullptr, "Providers tab shows Google Translate Free preset");
                CHECK_MSG(refresh_oc != nullptr, "Providers tab shows OpenCode Refresh Models button");
                if (test_active && use_qwen_mt && use_google) {
                    CHECK_MSG(std::abs(test_active->bounds.max.x - use_qwen_mt->bounds.max.x) <= 1.0f,
                              "Providers Test Active & Use Qwen-MT share exact right edge");
                    CHECK_MSG(std::abs(use_qwen_mt->bounds.max.x - use_google->bounds.max.x) <= 1.0f,
                              "Providers action buttons share exact right edge across cards");
                }
                float first_test_x = -1.0f;
                for (const auto& n : ui.semantic_tree()) {
                    if (n.role == strata::semantic_role::button &&
                        !strata::has_semantic_flag(n.flags, strata::semantic_flags::clipped) &&
                        n.name() == "Test") {
                        if (first_test_x < 0.0f) { first_test_x = n.bounds.max.x; }
                        else {
                            CHECK_MSG(std::abs(n.bounds.max.x - first_test_x) <= 1.0f,
                                      "All Providers Test buttons share exact right edge");
                        }
                    }
                }
            } else if (sc.tab == vrctt::ui::NavTab::models) {
                // Verify Models search inputs are present and Download/Delete buttons align cleanly
                // within their container (unframed card rows vs fixed-height scrollable child lists).
                int search_inputs = 0;
                std::vector<float> right_edges;
                for (const auto& n : ui.semantic_tree()) {
                    if (n.role == strata::semantic_role::text_input &&
                        !strata::has_semantic_flag(n.flags, strata::semantic_flags::clipped)) {
                        ++search_inputs;
                    }
                    if (n.role == strata::semantic_role::button &&
                        !strata::has_semantic_flag(n.flags, strata::semantic_flags::clipped) &&
                        (n.name() == "Download" || n.name() == "Delete" || n.name() == "Cancel")) {
                        bool matched = false;
                        for (float rx : right_edges) {
                            if (std::abs(n.bounds.max.x - rx) <= 1.0f) { matched = true; break; }
                        }
                        if (!matched) { right_edges.push_back(n.bounds.max.x); }
                    }
                }
                CHECK_MSG(search_inputs >= 1, "Models tab shows search inputs");
                CHECK_MSG(right_edges.size() <= 2,
                          "Models Download/Delete buttons align cleanly (at most 2 right edges: card vs scrollable list)");
            } else if (sc.tab == vrctt::ui::NavTab::settings && sc.subtab == 2) {
                const auto* add_btn = ui.find_semantic("Add", strata::semantic_role::button);
                const auto* blk_btn = ui.find_semantic("Block", strata::semantic_role::button);
                CHECK_MSG(add_btn != nullptr && blk_btn != nullptr,
                          "Glossary Add/Block buttons present");
                if (add_btn && blk_btn) {
                    CHECK_MSG(std::abs(add_btn->bounds.max.x - blk_btn->bounds.max.x) <= 1.5f,
                              "Glossary Add and Block buttons share exact right edge");
                }
            }
        }
    }

    // Verify Compact Live Mode renders cleanly with zero overflows across window sizes
    {
        settings.live_compact_mode = true;
        shell.set_tab(vrctt::ui::NavTab::live);
        for (const strata::vec2 sz : sizes) {
            diags.clear();
            for (int f = 0; f < 4; ++f) {
                strata::input_state in{};
                in.display_size = sz;
                in.delta_time   = 1.0f / 60.0f;
                ui.begin_frame(in);
                shell.frame(ui);
                ui.end_frame();
            }
            for (const auto& d : diags) {
                std::fprintf(stderr, "UI LINT DIAG [Live Compact @ %.0fx%.0f]: %s\n", sz.x, sz.y, d.c_str());
                ++g_failed;
            }
            for (const auto& is : ui.audit_ui()) {
                std::fprintf(stderr, "UI LINT AUDIT [Live Compact @ %.0fx%.0f] (%.*s): %s\n",
                             sz.x, sz.y, static_cast<int>(is.kind.size()), is.kind.data(), is.detail.c_str());
                ++g_failed;
            }
        }
        settings.live_compact_mode = false;
    }

    // Verify unified TTS Engine UI providers (Off / Windows / VOICEVOX+Aivis / OpenAI / Sherpa)
    // plus Live footer Mic Passthrough button render cleanly with zero overflows
    {
        shell.set_tab(vrctt::ui::NavTab::settings);
        shell.set_settings_subtab(1);
        for (int prov = 0; prov <= 4; ++prov) {
            settings.tts_provider                   = prov;
            settings.tts_direction                  = (prov == 4 || prov == 2) ? 1 : 0;
            settings.tts_passthrough_hotkey_enabled = (prov == 4);
            for (const strata::vec2 sz : {strata::vec2{760.0f, 480.0f}, strata::vec2{960.0f, 620.0f}}) {
                diags.clear();
                for (int f = 0; f < 4; ++f) {
                    strata::input_state in{};
                    in.display_size = sz;
                    in.delta_time   = 1.0f / 60.0f;
                    ui.begin_frame(in);
                    shell.frame(ui);
                    ui.end_frame();
                }
                for (const auto& d : diags) {
                    std::fprintf(stderr, "UI LINT DIAG [TTS Prov=%d @ %.0fx%.0f]: %s\n",
                                 prov, sz.x, sz.y, d.c_str());
                    ++g_failed;
                }
                for (const auto& is : ui.audit_ui()) {
                    std::fprintf(stderr, "UI LINT AUDIT [TTS Prov=%d @ %.0fx%.0f] (%.*s): %s\n",
                                 prov, sz.x, sz.y, static_cast<int>(is.kind.size()), is.kind.data(), is.detail.c_str());
                    ++g_failed;
                }
            }
        }

        // Audit Live view with outgoing TTS Passthrough toggle visible in footer
        shell.set_tab(vrctt::ui::NavTab::live);
        settings.tts_provider  = 4;
        settings.tts_direction = 1;
        for (const strata::vec2 sz : {strata::vec2{760.0f, 480.0f}, strata::vec2{960.0f, 620.0f}}) {
            diags.clear();
            for (int f = 0; f < 4; ++f) {
                strata::input_state in{};
                in.display_size = sz;
                in.delta_time   = 1.0f / 60.0f;
                ui.begin_frame(in);
                shell.frame(ui);
                ui.end_frame();
            }
            for (const auto& d : diags) {
                std::fprintf(stderr, "UI LINT DIAG [Live+TTS @ %.0fx%.0f]: %s\n", sz.x, sz.y, d.c_str());
                ++g_failed;
            }
            for (const auto& is : ui.audit_ui()) {
                std::fprintf(stderr, "UI LINT AUDIT [Live+TTS @ %.0fx%.0f] (%.*s): %s\n",
                             sz.x, sz.y, static_cast<int>(is.kind.size()), is.kind.data(), is.detail.c_str());
                ++g_failed;
            }
        }

        settings.tts_setup_mode                 = 0;
        settings.tts_provider                   = 0;
        settings.tts_direction                  = 0;
        settings.tts_passthrough_hotkey_enabled = false;
    }

    // Verify alternate multi-language pairs show dynamic labels without hardcoded RU/JA UI text or layout overflows
    {
        vrctt::core::Settings s_en_ko;
        s_en_ko.my_language     = "en";
        s_en_ko.target_language = "ko";
        vrctt::pipeline::Coordinator coord_ek{s_en_ko, env, glossary, models};
        vrctt::ui::Shell             shell_ek{win, hud, theme, s_en_ko, env, glossary, models, coord_ek};

        const Scenario ek_scenarios[] = {
            {"EN->KO Live", vrctt::ui::NavTab::live, 0},
            {"EN->KO Providers", vrctt::ui::NavTab::providers, 0},
            {"EN->KO Models", vrctt::ui::NavTab::models, 0},
            {"EN->KO Diagnostics", vrctt::ui::NavTab::diagnostics, 0},
            {"EN->KO Settings/Audio", vrctt::ui::NavTab::settings, 0},
            {"EN->KO Settings/Translation", vrctt::ui::NavTab::settings, 1},
            {"EN->KO Settings/Glossary", vrctt::ui::NavTab::settings, 2},
        };
        const strata::vec2 ek_sizes[] = {{760.0f, 480.0f}, {960.0f, 620.0f}};
        for (const strata::vec2 esz : ek_sizes) {
            for (const auto& sc : ek_scenarios) {
                shell_ek.set_tab(sc.tab);
                shell_ek.set_settings_subtab(sc.subtab);
                diags.clear();
                for (int f = 0; f < 4; ++f) {
                    strata::input_state in{};
                    in.display_size = esz;
                    in.delta_time   = 1.0f / 60.0f;
                    ui.begin_frame(in);
                    shell_ek.frame(ui);
                    ui.end_frame();
                }
                for (const auto& d : diags) {
                    std::fprintf(stderr, "UI LINT DIAG [%s @ %.0fx%.0f]: %s\n", sc.name, esz.x, esz.y, d.c_str());
                    ++g_failed;
                }
                for (const auto& is : ui.audit_ui()) {
                    std::fprintf(stderr, "UI LINT AUDIT [%s @ %.0fx%.0f] (%.*s): %s\n",
                                 sc.name, esz.x, esz.y,
                                 static_cast<int>(is.kind.size()), is.kind.data(), is.detail.c_str());
                    ++g_failed;
                }
                if (sc.tab == vrctt::ui::NavTab::live) {
                    CHECK_MSG(ui.find_semantic("Test EN -> KO", strata::semantic_role::button) != nullptr,
                              "Live welcome shows Test EN -> KO button");
                    CHECK_MSG(ui.find_semantic("Test KO -> EN", strata::semantic_role::button) != nullptr,
                              "Live welcome shows Test KO -> EN button");
                    CHECK_MSG(ui.find_semantic("Test RU -> JA", strata::semantic_role::button) == nullptr,
                              "Live welcome does not hardcode Test RU -> JA");
                } else if (sc.tab == vrctt::ui::NavTab::diagnostics) {
                    CHECK_MSG(ui.find_semantic("Test EN -> KO", strata::semantic_role::button) != nullptr,
                              "Diagnostics shows Test EN -> KO button");
                    CHECK_MSG(ui.find_semantic("Test RU -> JA", strata::semantic_role::button) == nullptr,
                              "Diagnostics does not hardcode Test RU -> JA");
                } else if (sc.tab == vrctt::ui::NavTab::settings && sc.subtab == 1) {
                    CHECK_MSG(ui.find_semantic("Japanese Only") == nullptr,
                              "Settings does not hardcode Japanese Only");
                    CHECK_MSG(ui.find_semantic("Japanese + Russian") == nullptr,
                              "Settings does not hardcode Japanese + Russian");
                }
            }
        }
    }
}

void lint_strata_layout_primitives()
{
    vrctt::ui::Theme theme;
    auto             created = vrctt::ui::create_context(theme.style(), 1.0f);
    CHECK_MSG(created.has_value(), "failed to create strata context for layout primitive checks");
    if (!created) { return; }

    strata::context ui{std::move(*created)};
    const vrctt::ui::FontSet fonts{};

    strata::rect r_line1{};
    strata::rect r_line2{};
    strata::rect r_btn{};
    strata::rect r_row{};
    strata::rect r_lbl{};
    strata::rect r_wrap_btn{};

    // Pump 4 frames so row & wrapped-hstack caches converge cleanly
    for (int f = 0; f < 4; ++f) {
        strata::input_state in{};
        in.display_size = {640.0f, 400.0f};
        in.delta_time   = 1.0f / 60.0f;
        ui.begin_frame(in);
        if (ui.begin_window("##layout_test", {0.0f, 0.0f}, {640.0f, 400.0f},
                            strata::window_flags::placed | strata::window_flags::no_title_bar)) {
            // 1. Multi-line column inside valign::center row must NEVER collide line 1 into line 2,
            //    and the shorter button in column 1 must vertically center against the full row.
            if (auto row = ui.row({strata::col_weight(1.0f), strata::col_fixed(80.0f)}, 8.0f, strata::valign::center)) {
                {
                    auto cf = ui.with_font(fonts.caption);
                    ui.badge("Configured", strata::toast_kind::info);
                    r_line1 = ui.item_rect();
                    ui.text_wrapped_colored(theme.pal().text_dim, "Works with Groq, Gemini, OpenRouter, Ollama, or LM Studio.");
                    r_line2 = ui.item_rect();
                }
                ui.row_next();
                ui.set_next_item_align(strata::halign::stretch);
                (void)ui.button("Test", strata::button_variant::outline);
                r_btn = ui.item_rect();
            }
            r_row = ui.item_rect();

            // 2. Wrapped hstack with shorter caption before taller button must vertically center both on line 0.
            if (auto h = ui.hstack("##wrap_center_test", {.gap = 6.0f, .align_y = strata::valign::center, .wrap = true})) {
                {
                    auto cf = ui.with_font(fonts.caption);
                    ui.text_dim("Quick Fill:");
                    r_lbl = ui.item_rect();
                }
                (void)ui.button("Groq (Qwen)", strata::button_variant::subtle);
                r_wrap_btn = ui.item_rect();
            }
        }
        ui.end_window();
        ui.end_frame();
    }

    CHECK_MSG(r_line1.max.y + 2.0f <= r_line2.min.y,
              "Strata valign::center row: line 1 badge must never collide with line 2 wrapped text");
    CHECK_MSG(std::abs(r_btn.center().y - r_row.center().y) <= 1.5f,
              "Strata valign::center row: shorter column button centers vertically with taller multi-line column");
    CHECK_MSG(std::abs(r_lbl.center().y - r_wrap_btn.center().y) <= 1.5f,
              "Strata wrapped hstack: shorter caption before taller button centers vertically");

    // 3. Nested scrollables must NOT chain wheel events to the parent scroller when reaching top or bottom.
    float outer_scroll = 0.0f;
    float inner_scroll = 0.0f;
    strata::rect inner_box{};
    const auto pump_nested_scroll = [&](strata::vec2 mouse, float wheel) {
        strata::input_state in{};
        in.display_size = {640.0f, 300.0f};
        in.delta_time   = 1.0f / 60.0f;
        in.mouse_pos    = mouse;
        in.wheel        = wheel;
        ui.begin_frame(in);
        if (ui.begin_window("##nested_scroll_test", {0.0f, 0.0f}, {640.0f, 300.0f},
                            strata::window_flags::placed | strata::window_flags::no_title_bar)) {
            outer_scroll = ui.scroll_y();
            if (auto sc = ui.child("##inner_scroll", {0.0f, 120.0f}, strata::child_flags::frame)) {
                for (int i = 0; i < 20; ++i) {
                    ui.textf("Inner row {}", i);
                }
                inner_scroll = ui.scroll_y();
            }
            inner_box = ui.item_rect();
            for (int i = 0; i < 30; ++i) {
                ui.textf("Outer row {}", i);
            }
        }
        ui.end_window();
        ui.end_frame();
    };

    for (int f = 0; f < 4; ++f) { pump_nested_scroll({100.0f, 60.0f}, 0.0f); }
    const strata::vec2 inside_inner = inner_box.center();

    // Scroll down far past the bottom of the inner list: inner scrolls, outer stays at 0!
    for (int f = 0; f < 40; ++f) { pump_nested_scroll(inside_inner, -3.0f); }
    for (int f = 0; f < 10; ++f) { pump_nested_scroll(inside_inner, 0.0f); }
    CHECK_MSG(inner_scroll > 20.0f, "Inner scrollable actually scrolled down");
    CHECK_MSG(outer_scroll == 0.0f, "Scrolling past bottom of inner scrollable must NOT scroll parent");

    // Scroll outer down a little (~40px) while hovered outside inner so inner stays visible, then scroll up past top of inner
    const strata::vec2 outside_inner{inside_inner.x, inner_box.max.y + 40.0f};
    pump_nested_scroll(outside_inner, -1.0f);
    for (int f = 0; f < 16; ++f) { pump_nested_scroll(outside_inner, 0.0f); }
    const float outer_before_up = outer_scroll;
    CHECK_MSG(outer_before_up > 10.0f, "Outer scrollable scrolls when pointer is outside inner");

    // Pick a point inside the visible portion of inner_box
    const strata::vec2 inside_inner_after{
        inner_box.center().x,
        std::clamp(inner_box.center().y, 12.0f, inner_box.max.y - 8.0f),
    };
    for (int f = 0; f < 40; ++f) { pump_nested_scroll(inside_inner_after, 3.0f); }
    for (int f = 0; f < 16; ++f) { pump_nested_scroll(inside_inner_after, 0.0f); }
    CHECK_MSG(inner_scroll == 0.0f, "Inner scrollable returned to top");
    CHECK_MSG(std::abs(outer_scroll - outer_before_up) <= 0.5f,
              "Scrolling past top of inner scrollable must NOT scroll parent");
}

void lint_vr_overlay_offscreen()
{
    vrctt::ui::Theme      theme;
    vrctt::core::Settings settings;
    settings.vr_overlay_anchor = vrctt::core::VrAnchorMode::left_arm;

    vrctt::pipeline::PipelineSnapshot snap;
    snap.my_language     = "ru";
    snap.target_language = "ja";
    {
        using Item = decltype(snap.items)::value_type;
        Item it1{};
        it1.id              = 1;
        it1.dir             = vrctt::core::UtteranceDirection::outgoing;
        it1.source_text     = "Привет, как дела?";
        it1.translated_text = "こんにちは、元気？";
        snap.items.push_back(std::move(it1));

        Item it2{};
        it2.id              = 2;
        it2.dir             = vrctt::core::UtteranceDirection::incoming;
        it2.source_text     = "元気だよ！今日はVRChat楽しいね";
        it2.translated_text = "Отлично! Сегодня в VRChat весело";
        snap.items.push_back(std::move(it2));
    }
    snap.live_peer_partial = "また後で話そう";

    vrctt::platform::VrOverlay vr;
    for (int fd : {-1, 0, 1}) {
        settings.vr_overlay_font_delta = fd;
        const auto res = vr.render_offscreen_test(snap, settings, theme);
        CHECK_MSG(res.ok, "VR overlay offscreen D3D11 render should succeed");
        CHECK_MSG(res.width == 800 && res.height == 420, "VR overlay texture should be 800x420");
        CHECK_MSG(res.non_empty_pixels > 250000, "VR overlay texture should fill the rounded HUD card cleanly");
        CHECK_MSG(res.diagnostics_count == 0, "VR overlay HUD card should produce zero Strata diagnostics");
    }
    settings.vr_overlay_font_delta = 0;

    // Optional live SteamVR compositor integration test (triggered via VRC_RTT_LIVE_OPENVR=1 when SteamVR is running)
    {
        const char* live_env = std::getenv("VRC_RTT_LIVE_OPENVR");
        if (live_env != nullptr && live_env[0] == '1') {
            settings.vr_overlay_enabled = true;
            settings.vr_overlay_anchor  = vrctt::core::VrAnchorMode::face_rigid;
            vr.request_reconnect();
            vr.step(snap, settings, theme, true);
            const auto st0 = vr.state();
            std::printf("[LIVE OPENVR] connect: status=%d tracked=%d tex=%llu msg='%s'\n",
                        static_cast<int>(st0.status), st0.anchor_tracked ? 1 : 0,
                        static_cast<unsigned long long>(st0.textures_submitted), st0.message.c_str());
            CHECK_MSG(st0.status == vrctt::platform::VrOverlayStatus::connected,
                      "Live SteamVR test: VrOverlay should connect to running SteamVR");
            CHECK_MSG(st0.textures_submitted >= 1,
                      "Live SteamVR test: VrOverlay should submit initial D3D11 texture");

            // Cycle all 5 anchor modes dynamically + world recenter
            for (int anc = 0; anc <= 4; ++anc) {
                settings.vr_overlay_anchor = static_cast<vrctt::core::VrAnchorMode>(anc);
                if (settings.vr_overlay_anchor == vrctt::core::VrAnchorMode::world) {
                    vr.request_recenter_world();
                }
                vr.mark_dirty();
                vr.step(snap, settings, theme, false);
                const auto st = vr.state();
                CHECK_MSG(st.status == vrctt::platform::VrOverlayStatus::connected,
                          "Live SteamVR test: VrOverlay should remain connected across anchor switches");
            }
            const auto st_end = vr.state();
            std::printf("[LIVE OPENVR] after 5-anchor cycle: tex=%llu alpha=%.2f\n",
                        static_cast<unsigned long long>(st_end.textures_submitted), st_end.effective_alpha);
            CHECK_MSG(st_end.textures_submitted >= 5,
                      "Live SteamVR test: dirty redraws should submit updated textures on anchor change");

            // Clean disable / detach
            settings.vr_overlay_enabled = false;
            vr.step(snap, settings, theme, false);
            CHECK_MSG(vr.state().status == vrctt::platform::VrOverlayStatus::disabled,
                      "Live SteamVR test: disabling should detach cleanly");
        } else {
            // Non-intrusive check: when SteamVR is not running, enabling must wait quietly without auto-launching it.
            settings.vr_overlay_enabled = true;
            vr.request_reconnect();
            vr.step(snap, settings, theme, false);
            const auto st = vr.state();
            CHECK_MSG(st.status == vrctt::platform::VrOverlayStatus::waiting_for_steamvr ||
                          st.status == vrctt::platform::VrOverlayStatus::connected,
                      "VrOverlay should either wait quietly for SteamVR or attach if already running");
            settings.vr_overlay_enabled = false;
            vr.step(snap, settings, theme, false);
        }
    }

    // Verify Settings -> SteamVR Overlay card lays out cleanly across all 5 anchor modes
    auto created = vrctt::ui::create_context(theme.style(), 1.0f);
    CHECK_MSG(created.has_value(), "failed to create context for VR settings layout lint");
    if (!created) { return; }
    strata::context          ui{std::move(*created)};
    std::vector<std::string> diags;
    ui.set_diagnostics({
        .report = [](void* user, const strata::diagnostic& d) noexcept {
            static_cast<std::vector<std::string>*>(user)->emplace_back(d.message);
        },
        .user = &diags,
    });
    vrctt::core::EnvConfig       env;
    vrctt::core::Glossary        glossary;
    vrctt::core::ModelManager    models;
    vrctt::pipeline::Coordinator coord{settings, env, glossary, models};
    vrctt::platform::Window      win;
    vrctt::platform::HudWindow   hud;
    vrctt::ui::Shell             shell{win, hud, theme, settings, env, glossary, models, coord, &vr};
    shell.set_tab(vrctt::ui::NavTab::settings);
    shell.set_settings_subtab(1);
    for (int anc = 0; anc <= 4; ++anc) {
        settings.vr_overlay_anchor = static_cast<vrctt::core::VrAnchorMode>(anc);
        for (const strata::vec2 sz : {strata::vec2{760.0f, 480.0f}, strata::vec2{960.0f, 620.0f}}) {
            diags.clear();
            for (int f = 0; f < 4; ++f) {
                strata::input_state in{};
                in.display_size = sz;
                in.delta_time   = 1.0f / 60.0f;
                ui.begin_frame(in);
                shell.frame(ui);
                ui.end_frame();
            }
            CHECK_MSG(diags.empty(), "VR overlay settings card should emit zero diagnostics for every anchor mode");
        }
    }
}

} // namespace

int main()
{
    lint_theme_palette();
    lint_strata_layout_primitives();
    lint_shell_layouts();
    lint_vr_overlay_offscreen();

    if (g_failed == 0) {
        std::printf("vrc_rtt_ui_lint: ALL UI LINT CHECKS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "vrc_rtt_ui_lint: %d ISSUE(S) FOUND\n", g_failed);
    return 1;
}
