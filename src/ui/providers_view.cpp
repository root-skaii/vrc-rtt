#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <format>
#include <string>

namespace vrctt::ui {

using namespace strata;

namespace {

void open_external_url(std::string_view url)
{
    const std::wstring wurl = core::text::widen(url);
    ::ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace

void Shell::draw_providers_view(Painter& p, const pipeline::PipelineSnapshot& snap)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();

    const auto& my_lang  = core::find_language(settings_.my_language);
    const auto& tgt_lang = core::find_language(settings_.target_language);

    const bool local_rt_installed  = models_.is_installed("llama-runtime-vulkan") ||
                                     models_.is_installed("llama-runtime-cuda") ||
                                     models_.is_installed("llama-runtime-cuda13") ||
                                     models_.is_installed("llama-runtime-cpu");
    const bool local_llm_installed = models_.is_installed(settings_.active_local_llm_id);

    auto friendly_model_name = [&](std::string_view id) -> std::string {
        if (const auto* e = models_.find(id)) { return e->name; }
        return std::string{id};
    };

    auto set_primary = [&](core::TranslatorProvider prov) {
        settings_.primary_provider = prov;
        (void)settings_.save(core::paths::settings_file());
        if (prov == core::TranslatorProvider::local_llm) {
            coord_.prewarm_local_llm_async();
        }
        ui.toast("Translator Updated",
                 std::format("Active provider: {}", core::provider_display_name(prov)),
                 toast_kind::success, 2.2f);
    };

    auto dispatch_test = [&](core::TranslatorProvider prov) {
        apply_env_buffers_to_config();
        coord_.test_provider_async(prov, provider_test_input_);
    };

    // Shared aligned provider header row: left badge + wrapped description, right Test (76px) + Use (108px).
    auto draw_provider_header = [&](const char* test_id,
                                    const char* use_id,
                                    std::string_view badge_text,
                                    toast_kind badge_kind,
                                    std::string_view meta_tag,
                                    std::string_view description,
                                    bool is_active,
                                    std::string_view use_label,
                                    auto on_test,
                                    auto on_use) {
        if (auto r = ui.row({col_weight(1.0f), col_fixed(76.0f), col_fixed(108.0f)}, tokens::space_sm, valign::center)) {
            if (auto h = ui.hstack(std::string{"##ph_"} + test_id, {.gap = tokens::space_sm, .align_y = valign::center})) {
                auto cf = ui.with_font(fonts_.caption);
                ui.badge(badge_text, badge_kind);
                if (!meta_tag.empty()) {
                    ui.text_dim(meta_tag);
                }
            }
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(pal.text_dim, description);
            }
            ui.row_next();
            ui.set_next_item_align(halign::stretch);
            if (p.icon_btn(glyph::play, std::format("Test##{}", test_id), button_variant::outline)) {
                on_test();
            }
            ui.row_next();
            {
                auto d = ui.disabled_if(is_active);
                ui.set_next_item_align(halign::stretch);
                if (ui.button(is_active ? std::format("Active##{}", use_id) : std::string{use_label}, button_variant::primary)) {
                    on_use();
                }
            }
        }
    };

    const auto test_rep = coord_.provider_test_snapshot();

    p.centered_column(tokens::max_page_col, [&] {
        // 1. Active Routing & Inline Benchmark Card
        if (auto card = p.card("Active Routing & Live Provider Test", glyph::lightning)) {
            static constexpr std::string_view k_provider_labels[] = {
                "OpenCode Go (Cloud LLM)",
                "Alibaba Qwen-MT (Dedicated MT)",
                "Alibaba Qwen Chat (Cloud LLM)",
                "Google Translate (Free, No Key)",
                "Local GGUF (llama-server)",
                "Custom OpenAI-Compatible",
                "DeepL API (Free / Pro)",
            };
            static constexpr std::string_view k_fallback_labels[] = {
                "None",
                "Local GGUF (Offline)",
                "Google Translate (Free)",
            };
            const item_list prov_items{k_provider_labels};
            const item_list fb_items{k_fallback_labels};

            int prov_idx = static_cast<int>(settings_.primary_provider);
            int fb_idx   = static_cast<int>(settings_.fallback_provider);

            if (auto r = ui.row({col_weight(1.2f), col_weight(1.0f)}, tokens::space_md)) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Primary Translation Provider");
                }
                ui.set_next_item_width(-1.0f);
                if (ui.combo("##prov_primary", prov_idx, prov_items)) {
                    settings_.primary_provider = static_cast<core::TranslatorProvider>(std::clamp(prov_idx, 0, 6));
                    (void)settings_.save(core::paths::settings_file());
                    if (settings_.primary_provider == core::TranslatorProvider::local_llm) {
                        coord_.prewarm_local_llm_async();
                    }
                }
                ui.row_next();
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Automatic Fallback (if Primary fails)");
                }
                ui.set_next_item_width(-1.0f);
                if (ui.combo("##prov_fallback", fb_idx, fb_items)) {
                    settings_.fallback_provider = static_cast<core::FallbackProvider>(std::clamp(fb_idx, 0, 2));
                    (void)settings_.save(core::paths::settings_file());
                }
            }

            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_dim(std::format("Inline Test Phrase ({} -> {} · does not send to VRChat)",
                                        my_lang.short_code, tgt_lang.short_code));
            }
            if (auto r = ui.row({col_weight(1.0f), col_fixed(108.0f)}, tokens::space_sm, valign::center)) {
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##prov_test_in", provider_test_input_, std::string{my_lang.sample_phrase},
                                    input_flags::clear_button);
                const bool enter_test = ui.item_focused() && ui.input_submitted();
                ui.row_next();
                ui.set_next_item_align(halign::stretch);
                if (p.icon_btn(glyph::play, "Test Active", button_variant::primary) || enter_test) {
                    dispatch_test(settings_.primary_provider);
                }
            }

            if (test_rep.has_result) {
                ui.separator();
                if (test_rep.running) {
                    if (auto h = ui.hstack("##pt_run", {.gap = tokens::space_sm, .align_y = valign::center})) {
                        ui.spinner(13.0f, pal.accent);
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim(std::format("Testing {}...", test_rep.engine_name));
                    }
                } else if (test_rep.ok) {
                    if (auto h = ui.hstack("##pt_ok", {.gap = tokens::space_sm, .align_y = valign::center})) {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.badge(std::format("{} · {:.0f} ms", test_rep.engine_name, test_rep.elapsed_ms),
                                 toast_kind::success);
                        ui.text_dim(std::format("{} -> {}", my_lang.short_code, tgt_lang.short_code));
                    }
                    {
                        auto lf = ui.with_font(fonts_.large);
                        ui.text_wrapped_colored(pal.text, test_rep.translated_text);
                    }
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(pal.text_dim, test_rep.source_text);
                        if (!test_rep.reading_or_check.empty()) {
                            ui.text_wrapped_colored(pal.text_faint, test_rep.reading_or_check);
                        }
                    }
                } else {
                    if (auto h = ui.hstack("##pt_err", {.gap = tokens::space_sm, .align_y = valign::center})) {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.badge(std::format("{} · Failed", test_rep.engine_name), toast_kind::error);
                        if (test_rep.elapsed_ms > 0.0) {
                            ui.text_dim(std::format("{:.0f} ms", test_rep.elapsed_ms));
                        }
                    }
                    ui.text_wrapped_colored(pal.danger, test_rep.error);
                }
            }

            ui.separator();
            if (ui.toggle("0 ms Short-Phrase Cache (instant reuse for repeated phrases <= 80 chars)",
                          settings_.translation_cache_enabled)) {
                (void)settings_.save(core::paths::settings_file());
            }
            if (auto h = ui.hstack("##env_bar", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                if (ui.button("Save Credentials (.env)", button_variant::outline)) {
                    apply_env_buffers_to_config();
                    if (core::save_env_keys(env_.env_path, env_)) {
                        coord_.reload_env(&api_test_status_);
                        ui.toast("Saved .env", "API keys & models saved locally (gitignored)", toast_kind::success, 2.8f);
                    } else {
                        ui.toast("Save Failed", "Could not write .env file", toast_kind::error, 3.5f);
                    }
                }
                if (ui.button("Reload .env", button_variant::subtle)) {
                    coord_.reload_env(&api_test_status_);
                    sync_env_buffers_from_config();
                }
                if (ui.button(std::format("Clear Cache ({})", snap.telemetry.cache_size), button_variant::subtle)) {
                    coord_.clear_translation_cache();
                    ui.toast("Cache Cleared", "Short-phrase translation cache emptied", toast_kind::info, 2.0f);
                }
            }
            if (!api_test_status_.empty()) {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(pal.text_dim, api_test_status_);
            }
        }

        // 2. OpenCode Go (Primary Cloud LLM)
        if (auto card = p.card("OpenCode Go (Cloud LLM)", glyph::cloud)) {
            const bool oc_active  = (settings_.primary_provider == core::TranslatorProvider::opencode);
            const bool oc_has_key = !core::text::trim(env_opencode_key_).empty();
            draw_provider_header(
                "oc", "oc_u",
                oc_active ? "Active" : (oc_has_key ? "Key Ready" : "Needs Key"),
                oc_active ? toast_kind::success : (oc_has_key ? toast_kind::info : toast_kind::warning),
                env_opencode_model_,
                "Cloud AI translator with conversation context, tone, glossary & back-check (uses no GPU memory).",
                oc_active, "Use OpenCode",
                [&] { dispatch_test(core::TranslatorProvider::opencode); },
                [&] {
                    apply_env_buffers_to_config();
                    set_primary(core::TranslatorProvider::opencode);
                });

            const auto oc_models = coord_.opencode_models_snapshot();
            std::vector<std::string> oc_ids;
            std::vector<std::string> oc_labels;
            if (!oc_models.models.empty()) {
                for (const auto& m : oc_models.models) {
                    oc_ids.push_back(m);
                    oc_labels.push_back(m);
                }
            } else {
                const std::pair<const char*, const char*> oc_def[] = {
                    {"qwen3.8-flash",      "qwen3.8-flash (Recommended)"},
                    {"claude-haiku-5-5",   "claude-haiku-5-5"},
                    {"glm-5.3-flash",      "glm-5.3-flash"},
                    {"deepseek-v4.1-flash","deepseek-v4.1-flash"},
                };
                for (const auto& [id, lbl] : oc_def) {
                    oc_ids.emplace_back(id);
                    oc_labels.emplace_back(lbl);
                }
            }
            int oc_sel = -1;
            for (std::size_t i = 0; i < oc_ids.size(); ++i) {
                if (oc_ids[i] == env_opencode_model_) {
                    oc_sel = static_cast<int>(i);
                    break;
                }
            }
            const int oc_custom_idx = static_cast<int>(oc_labels.size());
            oc_labels.emplace_back("Custom model...");
            if (oc_sel < 0 || oc_model_custom_) {
                oc_sel = oc_custom_idx;
            }

            if (auto r = ui.row({col_weight(1.05f), col_weight(1.15f), col_fixed(134.0f)}, tokens::space_md, valign::bottom)) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("API Key");
                }
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##oc_key", env_opencode_key_, "Paste OpenCode Go key...",
                                    input_flags::password | input_flags::reveal);
                ui.row_next();
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim(!oc_models.models.empty()
                                    ? std::format("Model ({} live from server)", oc_models.models.size())
                                    : "Model");
                }
                ui.set_next_item_width(-1.0f);
                if (ui.combo("##oc_model_cb", oc_sel, item_list{oc_labels})) {
                    if (oc_sel == oc_custom_idx) {
                        oc_model_custom_ = true;
                    } else if (oc_sel >= 0 && oc_sel < oc_custom_idx) {
                        oc_model_custom_    = false;
                        env_opencode_model_ = oc_ids[static_cast<std::size_t>(oc_sel)];
                    }
                }
                ui.row_next();
                ui.set_next_item_align(halign::stretch);
                {
                    auto d = ui.disabled_if(oc_models.loading);
                    if (p.icon_btn(glyph::refresh, oc_models.loading ? "Loading..." : "Refresh", button_variant::outline)) {
                        apply_env_buffers_to_config();
                        coord_.fetch_opencode_models_async();
                    }
                }
            }
            if (oc_sel == oc_custom_idx) {
                if (auto r = ui.row({col_weight(1.0f), col_weight(1.0f)}, tokens::space_md)) {
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Custom Model ID");
                    }
                    ui.set_next_item_width(-1.0f);
                    (void)ui.input_text("##oc_model", env_opencode_model_, "qwen3.8-flash");
                    ui.row_next();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Custom Base URL");
                    }
                    ui.set_next_item_width(-1.0f);
                    (void)ui.input_text("##oc_url", env_opencode_url_, "https://opencode.ai/zen/go/v1");
                }
            } else if (ui.collapsing_header("Advanced OpenCode Endpoint##oc_adv")) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Base URL");
                }
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##oc_url_adv", env_opencode_url_, "https://opencode.ai/zen/go/v1");
            }
            if (oc_models.loading) {
                if (auto h = ui.hstack("##oc_m_load", {.gap = tokens::space_sm, .align_y = valign::center})) {
                    ui.spinner(12.0f, pal.accent);
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Fetching available models...");
                }
            }
            if (!oc_models.error.empty()) {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(pal.warning, std::format("/models: {}", oc_models.error));
            }
        }

        // 3. Google Translate (Free, Zero-Key - testable anytime)
        if (auto card = p.card("Google Translate (Free · Zero Setup)", glyph::globe)) {
            const bool g_active = (settings_.primary_provider == core::TranslatorProvider::google_free);
            draw_provider_header(
                "gg", "gg_u",
                g_active ? "Active" : "Free · No Key",
                g_active ? toast_kind::success : toast_kind::info,
                "No account required",
                "Free, zero-setup translation with no API key or GPU memory required.",
                g_active, "Use Google",
                [&] { dispatch_test(core::TranslatorProvider::google_free); },
                [&] { set_primary(core::TranslatorProvider::google_free); });
        }

        // 4. Local GGUF Offline Engine
        if (auto card = p.card("Local Offline Translator (llama-server GGUF)", glyph::desktop)) {
            const bool loc_active = (settings_.primary_provider == core::TranslatorProvider::local_llm);
            const bool loc_ready  = local_rt_installed && local_llm_installed;
            const std::string_view loc_badge = loc_active ? "Active" : (snap.local_llm_running ? "Running" : (loc_ready ? "Ready" : "Needs Download"));
            const toast_kind       loc_kind  = (loc_active || snap.local_llm_running) ? toast_kind::success : (loc_ready ? toast_kind::info : toast_kind::warning);

            draw_provider_header(
                "loc", "loc_u",
                loc_badge, loc_kind,
                settings_.local_llm_gpu ? "GPU / Hybrid" : "CPU",
                std::format("Active local model: {} (runs offline on your PC).",
                            friendly_model_name(settings_.active_local_llm_id)),
                loc_active, "Use Local",
                [&] { dispatch_test(core::TranslatorProvider::local_llm); },
                [&] { set_primary(core::TranslatorProvider::local_llm); });

            if (ui.toggle("Run Local Translator on GPU (turn OFF if VRChat is at 100% GPU)", settings_.local_llm_gpu)) {
                (void)settings_.save(core::paths::settings_file());
            }
            if (settings_.local_llm_gpu) {
                (void)ui.slider("GPU Offload Layers (99 = full GPU; lower splits larger models to RAM)",
                                settings_.local_llm_gpu_layers, 0, 99);
                if (ui.item_deactivated_after_edit()) {
                    (void)settings_.save(core::paths::settings_file());
                }
            }
            if (p.icon_btn(glyph::models, "Manage Local Models & Runtime", button_variant::outline)) {
                tab_ = NavTab::models;
            }
        }

        // 5. Alibaba DashScope - Official Qwen API (Qwen-MT + Qwen Chat)
        if (auto card = p.card("Alibaba DashScope (Official Qwen API)", glyph::cloud)) {
            const bool ds_has_key = !core::text::trim(env_dashscope_key_).empty();
            const bool mt_active  = (settings_.primary_provider == core::TranslatorProvider::dashscope_qwen_mt);
            const bool ch_active  = (settings_.primary_provider == core::TranslatorProvider::dashscope_qwen);

            if (auto r = ui.row({col_weight(1.0f), col_fixed(142.0f)}, tokens::space_md, valign::center)) {
                if (auto hl = ui.hstack("##ds_hdr_l", {.gap = tokens::space_sm, .align_y = valign::center})) {
                    auto cf = ui.with_font(fonts_.caption);
                    if (mt_active) {
                        ui.badge("Active: Qwen-MT", toast_kind::success);
                    } else if (ch_active) {
                        ui.badge("Active: Qwen Chat", toast_kind::success);
                    } else if (ds_has_key) {
                        ui.badge("Key Ready", toast_kind::info);
                    } else {
                        ui.badge("Needs API Key", toast_kind::warning);
                    }
                    ui.text_dim(env_dashscope_region_ == 1 ? "Region: China (Beijing)" : "Region: Intl (Singapore)");
                }
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_wrapped_colored(pal.text_dim,
                                            "Official Qwen API (supports both dedicated translation and chat models).");
                }
                ui.row_next();
                ui.set_next_item_align(halign::stretch);
                if (ui.button("Get DashScope Key", button_variant::outline)) {
                    open_external_url(env_dashscope_region_ == 1
                                          ? "https://bailian.console.aliyun.com/"
                                          : "https://modelstudio.console.alibabacloud.com/");
                }
            }

            if (auto r = ui.row({col_weight(1.3f), col_weight(0.9f)}, tokens::space_md)) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("DashScope API Key");
                }
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##ds_key", env_dashscope_key_, "sk-...",
                                    input_flags::password | input_flags::reveal);
                ui.row_next();
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Endpoint Region");
                }
                ui.set_next_item_width(-1.0f);
                (void)ui.segmented("##ds_reg", {"Intl (Singapore)", "China (Beijing)"}, env_dashscope_region_);
            }

            ui.separator();

            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_dim("Translation Model (Dedicated MT + Glossary)");
            }
            {
                const std::vector<std::string> mt_ids{"qwen-mt-flash", "qwen-mt-plus", "qwen-mt-lite"};
                const std::vector<std::string> mt_labels{
                    "qwen-mt-flash (Recommended · Fast)",
                    "qwen-mt-plus (Higher Quality)",
                    "qwen-mt-lite (Ultra-Light)",
                    "Custom model...",
                };
                int mt_sel = 3;
                if (!ds_mt_model_custom_) {
                    for (std::size_t i = 0; i < mt_ids.size(); ++i) {
                        if (mt_ids[i] == env_dashscope_mt_model_) { mt_sel = static_cast<int>(i); break; }
                    }
                }
                if (auto r = ui.row({col_weight(1.0f), col_fixed(76.0f), col_fixed(108.0f)}, tokens::space_sm, valign::center)) {
                    ui.set_next_item_width(-1.0f);
                    if (ui.combo("##ds_mt_cb", mt_sel, item_list{mt_labels})) {
                        if (mt_sel == 3) {
                            ds_mt_model_custom_ = true;
                        } else if (mt_sel >= 0 && mt_sel < 3) {
                            ds_mt_model_custom_     = false;
                            env_dashscope_mt_model_ = mt_ids[static_cast<std::size_t>(mt_sel)];
                        }
                    }
                    ui.row_next();
                    ui.set_next_item_align(halign::stretch);
                    if (ui.button("Test##ds_mt", button_variant::outline)) {
                        dispatch_test(core::TranslatorProvider::dashscope_qwen_mt);
                    }
                    ui.row_next();
                    {
                        auto d = ui.disabled_if(mt_active);
                        ui.set_next_item_align(halign::stretch);
                        if (ui.button(mt_active ? "Active##ds_mt_u" : "Use Qwen-MT", button_variant::primary)) {
                            apply_env_buffers_to_config();
                            set_primary(core::TranslatorProvider::dashscope_qwen_mt);
                        }
                    }
                }
                if (mt_sel == 3) {
                    ui.set_next_item_width(-1.0f);
                    (void)ui.input_text("##ds_mt_m", env_dashscope_mt_model_, "qwen-mt-flash");
                }
            }

            ui.separator();

            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_dim("Chat Model (Context + Tone + Back-Check)");
            }
            {
                const std::vector<std::string> ch_ids{"qwen-flash", "qwen-turbo", "qwen-plus"};
                const std::vector<std::string> ch_labels{
                    "qwen-flash (Recommended · Fast)",
                    "qwen-turbo",
                    "qwen-plus (Highest Nuance)",
                    "Custom model...",
                };
                int ch_sel = 3;
                if (!ds_chat_model_custom_) {
                    for (std::size_t i = 0; i < ch_ids.size(); ++i) {
                        if (ch_ids[i] == env_dashscope_chat_model_) { ch_sel = static_cast<int>(i); break; }
                    }
                }
                if (auto r = ui.row({col_weight(1.0f), col_fixed(76.0f), col_fixed(108.0f)}, tokens::space_sm, valign::center)) {
                    ui.set_next_item_width(-1.0f);
                    if (ui.combo("##ds_ch_cb", ch_sel, item_list{ch_labels})) {
                        if (ch_sel == 3) {
                            ds_chat_model_custom_ = true;
                        } else if (ch_sel >= 0 && ch_sel < 3) {
                            ds_chat_model_custom_     = false;
                            env_dashscope_chat_model_ = ch_ids[static_cast<std::size_t>(ch_sel)];
                        }
                    }
                    ui.row_next();
                    ui.set_next_item_align(halign::stretch);
                    if (ui.button("Test##ds_ch", button_variant::outline)) {
                        dispatch_test(core::TranslatorProvider::dashscope_qwen);
                    }
                    ui.row_next();
                    {
                        auto d = ui.disabled_if(ch_active);
                        ui.set_next_item_align(halign::stretch);
                        if (ui.button(ch_active ? "Active##ds_ch_u" : "Use Qwen Chat", button_variant::primary)) {
                            apply_env_buffers_to_config();
                            set_primary(core::TranslatorProvider::dashscope_qwen);
                        }
                    }
                }
                if (ch_sel == 3) {
                    ui.set_next_item_width(-1.0f);
                    (void)ui.input_text("##ds_ch_m", env_dashscope_chat_model_, "qwen-flash");
                }
            }
        }

        // 6. Custom OpenAI-Compatible (with 1-click quick templates for Groq / Gemini / OpenRouter / Ollama / LM Studio)
        if (auto card = p.card("Custom OpenAI-Compatible Endpoint", glyph::link)) {
            const bool cu_active = (settings_.primary_provider == core::TranslatorProvider::custom_openai);
            const bool cu_ready  = !core::text::trim(env_custom_url_).empty() && !core::text::trim(env_custom_model_).empty();
            draw_provider_header(
                "cu", "cu_u",
                cu_active ? "Active" : (cu_ready ? "Configured" : "Not Set"),
                cu_active ? toast_kind::success : (cu_ready ? toast_kind::info : toast_kind::warning),
                cu_ready ? env_custom_model_ : "OpenAI-compatible",
                "Works with Groq, Gemini, OpenRouter, DeepSeek, Ollama, or LM Studio.",
                cu_active, "Use Custom",
                [&] { dispatch_test(core::TranslatorProvider::custom_openai); },
                [&] {
                    apply_env_buffers_to_config();
                    set_primary(core::TranslatorProvider::custom_openai);
                });

            const auto cu_models = coord_.custom_models_snapshot();
            if (auto h = ui.hstack("##cu_tpls", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Quick Fill:");
                }
                if (ui.button("Cerebras (8B)", button_variant::subtle)) {
                    env_custom_url_   = "https://api.cerebras.ai/v1";
                    env_custom_model_ = "llama3.1-8b";
                }
                if (ui.button("Cerebras (Qwen3)", button_variant::subtle)) {
                    env_custom_url_   = "https://api.cerebras.ai/v1";
                    env_custom_model_ = "qwen-3-32b";
                }
                if (ui.button("Groq (8B 14k)", button_variant::subtle)) {
                    env_custom_url_   = "https://api.groq.com/openai/v1";
                    env_custom_model_ = "llama-3.1-8b-instant";
                }
                if (ui.button("Groq (Qwen)", button_variant::subtle)) {
                    env_custom_url_   = "https://api.groq.com/openai/v1";
                    env_custom_model_ = "qwen/qwen3-32b";
                }
                if (ui.button("Gemini (Gemma)", button_variant::subtle)) {
                    env_custom_url_   = "https://generativelanguage.googleapis.com/v1beta/openai";
                    env_custom_model_ = "gemma-3-27b-it";
                }
                if (ui.button("Gemini (Flash)", button_variant::subtle)) {
                    env_custom_url_   = "https://generativelanguage.googleapis.com/v1beta/openai";
                    env_custom_model_ = "gemini-2.5-flash-lite";
                }
                if (ui.button("NVIDIA NIM", button_variant::subtle)) {
                    env_custom_url_   = "https://integrate.api.nvidia.com/v1";
                    env_custom_model_ = "meta/llama-3.1-8b-instruct";
                }
                if (ui.button("OpenRouter", button_variant::subtle)) {
                    env_custom_url_   = "https://openrouter.ai/api/v1";
                    env_custom_model_ = "qwen/qwen3-30b-a3b:free";
                }
                if (ui.button("Ollama", button_variant::subtle)) {
                    env_custom_url_   = "http://127.0.0.1:11434/v1";
                    env_custom_model_ = "qwen3:8b";
                }
                if (ui.button("LM Studio", button_variant::subtle)) {
                    env_custom_url_   = "http://127.0.0.1:1234/v1";
                    env_custom_model_ = "local-model";
                }
                {
                    auto d = ui.disabled_if(cu_models.loading);
                    if (ui.button(cu_models.loading ? "Loading...##cu" : "Refresh Models##cu", button_variant::outline)) {
                        apply_env_buffers_to_config();
                        coord_.fetch_custom_models_async();
                    }
                }
            }

            if (auto r = ui.row({col_weight(1.0f), col_weight(1.2f), col_weight(0.95f)}, tokens::space_md)) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("API Key");
                }
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##ckey", env_custom_key_, "sk-... (optional for local)",
                                    input_flags::password | input_flags::reveal);
                ui.row_next();
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Base URL");
                }
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##curl", env_custom_url_, "https://api.openai.com/v1");
                ui.row_next();
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim(!cu_models.models.empty()
                                    ? std::format("Model ({} live)", cu_models.models.size())
                                    : "Model");
                }
                ui.set_next_item_width(-1.0f);
                if (!cu_models.models.empty() && !custom_model_custom_) {
                    std::vector<std::string> cu_labels = cu_models.models;
                    int cu_sel = -1;
                    for (std::size_t i = 0; i < cu_models.models.size(); ++i) {
                        if (cu_models.models[i] == env_custom_model_) {
                            cu_sel = static_cast<int>(i);
                            break;
                        }
                    }
                    const int cu_custom_idx = static_cast<int>(cu_labels.size());
                    cu_labels.emplace_back("Custom model...");
                    if (cu_sel < 0) { cu_sel = cu_custom_idx; }
                    if (ui.combo("##cu_live_models", cu_sel, item_list{cu_labels})) {
                        if (cu_sel == cu_custom_idx) {
                            custom_model_custom_ = true;
                        } else if (cu_sel >= 0 && cu_sel < cu_custom_idx) {
                            env_custom_model_ = cu_models.models[static_cast<std::size_t>(cu_sel)];
                        }
                    }
                } else {
                    (void)ui.input_text("##cmod", env_custom_model_, "qwen/qwen3-32b");
                }
            }
            if (!cu_models.models.empty() && custom_model_custom_) {
                if (ui.button("Back to Live Model Dropdown", button_variant::subtle)) {
                    custom_model_custom_ = false;
                }
            }
            if (cu_models.loading) {
                if (auto h = ui.hstack("##cu_m_load", {.gap = tokens::space_sm, .align_y = valign::center})) {
                    ui.spinner(12.0f, pal.accent);
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("Fetching available models..");
                }
            }
            if (!cu_models.error.empty()) {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(pal.warning, std::format("/models: {}", cu_models.error));
            }
        }

        // 7. DeepL REST API v2 (Free 500k chars/mo or Pro)
        if (auto card = p.card("DeepL API (Free / Pro · Dedicated MT)", glyph::translate)) {
            const bool dl_active  = (settings_.primary_provider == core::TranslatorProvider::deepl);
            const bool dl_has_key = !core::text::trim(env_deepl_key_).empty();
            const bool dl_is_free = core::text::trim(env_deepl_key_).ends_with(":fx") ||
                                    core::text::trim(env_deepl_key_).ends_with(":FX");
            draw_provider_header(
                "dl", "dl_u",
                dl_active ? "Active" : (dl_has_key ? (dl_is_free ? "Free Key Ready" : "Pro Key Ready") : "Needs Key"),
                dl_active ? toast_kind::success : (dl_has_key ? toast_kind::info : toast_kind::warning),
                dl_has_key ? (dl_is_free ? "api-free.deepl.com" : "api.deepl.com") : "500k chars/mo free tier",
                "High-precision dedicated neural MT with native formality control & zero GPU usage (Free keys end in :fx).",
                dl_active, "Use DeepL",
                [&] { dispatch_test(core::TranslatorProvider::deepl); },
                [&] {
                    apply_env_buffers_to_config();
                    set_primary(core::TranslatorProvider::deepl);
                });

            if (auto r = ui.row({col_weight(1.0f), col_fixed(136.0f)}, tokens::space_sm, valign::center)) {
                ui.set_next_item_width(-1.0f);
                (void)ui.input_text("##dl_key", env_deepl_key_, "Paste DeepL API key (Free ends with :fx)...",
                                    input_flags::password | input_flags::reveal);
                ui.row_next();
                ui.set_next_item_align(halign::stretch);
                if (ui.button("Get DeepL Key", button_variant::outline)) {
                    open_external_url("https://www.deepl.com/en/your-account/keys");
                }
            }
        }
    });
}

} // namespace vrctt::ui
