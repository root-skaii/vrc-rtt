#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <vector>

namespace vrctt::ui {

using namespace strata;

namespace {

bool is_dedicated_mt_model(std::string_view id) noexcept
{
    return id.starts_with("plamo-") || id.starts_with("hymt3-");
}

bool matches_model_query(const core::ModelCatalogEntry& e, std::string_view folded_q)
{
    if (folded_q.empty()) { return true; }
    auto has = [&](std::string_view hay) {
        return core::text::to_lower_ascii(hay).find(folded_q) != std::string::npos;
    };
    return has(e.name) || has(e.id) || has(e.tier_badge) || has(e.description) || has(e.supported_lang);
}

std::string format_multi_lang_badge(std::string_view supported_lang)
{
    if (supported_lang == "ru,en") { return "RU+EN"; }
    if (supported_lang == "zh,zh-tw") { return "ZH"; }
    if (supported_lang == "zh,en") { return "ZH+EN"; }
    if (supported_lang == "ja,zh,zh-tw,ko,en") { return "CJK+EN"; }
    std::size_t count = 1;
    for (char ch : supported_lang) {
        if (ch == ',') { ++count; }
    }
    if (count >= 20) { return std::format("{}+ LANGS", count); }
    if (supported_lang.find("ru") != std::string_view::npos &&
        supported_lang.find("de") != std::string_view::npos &&
        supported_lang.find("fr") != std::string_view::npos) {
        return "EU+RU";
    }
    return std::format("{} LANGS", count);
}

} // namespace

void Shell::draw_models_view(Painter& p, const pipeline::PipelineSnapshot& snap)
{
    context&       ui          = p.ui();
    const Palette& pal         = p.pal();
    const auto     sys         = coord_.sysinfo();
    const auto     active_list = models_.active_downloads();

    bool runtime_dl_busy = false;
    for (const auto& a : active_list) {
        if (const auto* ae = models_.find(a.entry_id); ae && ae->kind == core::ModelKind::llama_runtime) {
            runtime_dl_busy = true;
            break;
        }
    }

    auto friendly_name = [&](std::string_view id) -> std::string {
        if (const auto* e = models_.find(id)) { return e->name; }
        return std::string{id};
    };

    const bool local_rt_installed  = models_.is_installed("llama-runtime-vulkan") ||
                                     models_.is_installed("llama-runtime-cuda") ||
                                     models_.is_installed("llama-runtime-cuda13") ||
                                     models_.is_installed("llama-runtime-cpu");
    const bool sherpa_rt_installed = models_.is_installed("sherpa-runtime");
    const bool local_llm_installed = models_.is_installed(settings_.active_local_llm_id);

    const auto& my_lang = core::find_language(settings_.my_language);
    const auto& tg_lang = core::find_language(settings_.target_language);

    constexpr float k_fixed_list_h = 260.0f;

    p.centered_column(tokens::max_page_col, [&] {
        // 1. Local Models & Hardware Summary
        if (auto card = p.card("Local Models & Hardware Summary", glyph::chip)) {
            const std::string& mic_asr_id  = settings_.active_whisper_id;
            const std::string& peer_asr_id = settings_.effective_peer_asr_id();
            const bool         same_asr    = (mic_asr_id == peer_asr_id);
            const std::string  mic_state   = snap.whisper_loading
                ? "Loading..."
                : (snap.mic_asr_loaded ? snap.mic_asr_backend : "Not loaded");
            const std::string  peer_state  = snap.whisper_loading
                ? "Loading..."
                : (snap.peer_asr_loaded ? snap.peer_asr_backend : "Not loaded");

            const std::string_view vad_label = snap.ten_vad_loaded
                ? "TEN VAD (16 ms)"
                : (snap.silero_loaded ? "Silero VAD" : "Volume fallback");
            std::string dn_suffix;
            if (snap.dpdfnet_loaded)    { dn_suffix += " · DPDFNet 12dB"; }
            if (snap.ced_tagger_loaded) { dn_suffix += " · CED Router"; }
            if (snap.gtcrn_loaded)      { dn_suffix += " · GTCRN Mic"; }

            if (same_asr) {
                ui.text_wrapped_colored(snap.mic_asr_loaded ? pal.success : pal.warning,
                                        std::format("S2T ({} + {}): {}  [{}]  ·  VAD: {}{}",
                                                    my_lang.short_code, tg_lang.short_code,
                                                    friendly_name(mic_asr_id), mic_state,
                                                    vad_label, dn_suffix));
            } else {
                ui.text_wrapped_colored(snap.mic_asr_loaded ? pal.success : pal.warning,
                                        std::format("Mic S2T ({}): {}  [{}]",
                                                    my_lang.short_code, friendly_name(mic_asr_id), mic_state));
                ui.text_wrapped_colored(snap.peer_asr_loaded ? pal.success : pal.warning,
                                        std::format("VRChat S2T ({}): {}  [{}]  ·  VAD: {}{}",
                                                    tg_lang.short_code, friendly_name(peer_asr_id), peer_state,
                                                    vad_label, dn_suffix));
            }

            const std::string llm_name = friendly_name(settings_.active_local_llm_id);
            const std::string llm_hw   = settings_.local_llm_gpu
                ? (settings_.local_llm_gpu_layers >= 99 ? "GPU" : std::format("GPU {}L + CPU", settings_.local_llm_gpu_layers))
                : "CPU";
            const std::string llm_rt_state = snap.local_llm_running
                ? "Running"
                : ((local_rt_installed && local_llm_installed) ? "Ready" : "Not installed");

            ui.text_wrapped_colored(
                (local_rt_installed && local_llm_installed) ? pal.accent_hover : pal.text_dim,
                std::format("Local GGUF: {} ({}, {})  ·  Translator: {}  ·  TTS: {}",
                            llm_name, llm_hw, llm_rt_state,
                            core::provider_display_name(settings_.primary_provider),
                            snap.tts_backend_label));

            if (auto r = ui.row({col_weight(1.0f), col_fixed(236.0f)}, tokens::space_md, valign::center)) {
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_wrapped_colored(
                        pal.text_faint,
                        std::format("Hardware: {} ({} MB VRAM) · Vulkan {} · {} CPU threads",
                                    sys.gpu_name, sys.gpu_vram_mb,
                                    sys.has_vulkan ? "Ready" : "Off",
                                    sys.cpu_threads));
                }
                ui.row_next();
                ui.set_next_item_align(halign::stretch);
                if (p.icon_btn(glyph::cloud, "Configure Cloud & API Engines", button_variant::outline)) {
                    tab_ = NavTab::providers;
                }
            }
        }

        // Reusable uniform model row renderer with Strata per-column valign::center
        auto draw_model_row = [&](std::size_t cat_idx,
                                  bool is_slot_active,
                                  bool is_other_slot_active,
                                  std::string_view other_slot_label,
                                  bool is_recommended,
                                  bool show_sep_after,
                                  auto on_use) {
            const auto& entry = models_.catalog()[cat_idx];
            ui.push_id(entry.id);

            const auto          st        = models_.status_for(entry.id);
            const bool          installed = models_.is_installed(entry.id);
            const std::uint64_t sz_bytes  = installed ? models_.installed_size_bytes(entry.id) : entry.expected_bytes;
            const double        sz_mb     = static_cast<double>(sz_bytes) / (1024.0 * 1024.0);

            const bool is_downloading = (st.state == core::DownloadState::downloading);
            const bool is_extracting  = (st.state == core::DownloadState::extracting);
            const bool is_loading_asr =
                snap.whisper_loading && installed && (is_slot_active || is_other_slot_active) &&
                (entry.kind == core::ModelKind::whisper_asr || entry.kind == core::ModelKind::silero_vad);
            const bool is_busy = is_downloading || is_extracting;

            const bool needs_sherpa_tts_upgrade =
                (entry.kind == core::ModelKind::sherpa_runtime && installed && !models_.sherpa_runtime_has_tts());

            if (auto r = ui.row({col_weight(1.0f), col_fixed(176.0f)}, tokens::space_md, valign::center)) {
                if (auto h = ui.hstack("##m_title", {.gap = tokens::space_sm, .align_y = valign::center})) {
                    {
                        auto bf = ui.with_font(fonts_.bold);
                        ui.text(entry.name);
                    }
                    if (entry.is_single_language()) {
                        const item_result fl = ui.custom_item("##m_flag", {17.0f, 11.0f});
                        p.draw_flag(fl.bounds, entry.supported_lang, 2.0f);
                    }
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        if (entry.is_single_language()) {
                            ui.badge(core::find_language(entry.supported_lang).short_code, toast_kind::info);
                        } else if (!entry.supported_lang.empty()) {
                            ui.badge(format_multi_lang_badge(entry.supported_lang), toast_kind::info);
                        }
                        if (is_downloading) {
                            ui.badge("Downloading", toast_kind::info);
                        } else if (is_extracting) {
                            ui.badge("Extracting", toast_kind::info);
                        } else if (is_loading_asr) {
                            ui.badge("Loading", toast_kind::info);
                        } else if (entry.kind == core::ModelKind::tts_server && installed) {
                            const char* ep_port = (entry.id == "aivisspeech-engine") ? "10101"
                                                : (entry.id == "voicevox-engine")    ? "50021"
                                                : (entry.id == "gptsovits-engine")   ? "9880"
                                                                                     : "8080";
                            const bool matches_sc = (snap.tts_sidecar_health_url.find(ep_port) != std::string::npos);
                            if (matches_sc && snap.tts_sidecar_starting) {
                                ui.badge("Starting", toast_kind::info);
                            } else if (matches_sc && snap.tts_sidecar_running) {
                                ui.badge("Running", toast_kind::success);
                            } else if (is_slot_active) {
                                ui.badge("Standby", toast_kind::success);
                            } else {
                                ui.badge("Installed", toast_kind::info);
                            }
                        } else if (is_slot_active && installed) {
                            if (entry.kind == core::ModelKind::local_llm_gguf) {
                                ui.badge(snap.local_llm_running ? "Running" : "Active (Standby)", toast_kind::success);
                            } else {
                                ui.badge(is_other_slot_active ? "Active (Both)" : "Active", toast_kind::success);
                            }
                        } else if (is_other_slot_active && installed && !other_slot_label.empty()) {
                            ui.badge(other_slot_label, toast_kind::info);
                        } else if (needs_sherpa_tts_upgrade) {
                            ui.badge("No TTS", toast_kind::warning);
                        } else if (installed) {
                            ui.badge("Installed", toast_kind::info);
                        } else if (is_recommended) {
                            ui.badge("Recommended", toast_kind::success);
                        }
                    }
                }

                if (is_downloading) {
                    const double done_mb  = static_cast<double>(st.bytes_done) / (1024.0 * 1024.0);
                    const double total_mb = static_cast<double>(st.bytes_total) / (1024.0 * 1024.0);
                    const float  frac     = (st.bytes_total > 0)
                        ? static_cast<float>(static_cast<double>(st.bytes_done) / static_cast<double>(st.bytes_total))
                        : 0.0f;
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(pal.text_dim,
                                                std::format("{}  ·  {:.1f} / {:.1f} MB ({:.0f}%)",
                                                            entry.description, done_mb, total_mb, frac * 100.0f));
                    }
                    ui.progress_bar(frac);
                } else if (is_extracting) {
                    if (auto eh = ui.hstack("##m_ext", {.gap = tokens::space_sm, .align_y = valign::center})) {
                        ui.spinner(12.0f);
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_ellipsis(!st.status_detail.empty()
                                             ? st.status_detail
                                             : std::format("{}  ·  Extracting files...", entry.description));
                    }
                } else {
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(pal.text_dim,
                                                std::format("{}  ·  {:.1f} MB", entry.description, sz_mb));
                    }
                    if (st.state == core::DownloadState::failed && !st.error.empty()) {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(pal.danger, st.error);
                    } else if (st.state == core::DownloadState::cancelled) {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(pal.warning, "Cancelled - click Download to retry");
                    }
                }

                ui.row_next();

                auto begin_download = [&] { queue_model_download(entry); };

                if (is_downloading) {
                    ui.set_next_item_width(106.0f);
                    ui.set_next_item_align(halign::right);
                    if (p.icon_btn(glyph::close, "Cancel", button_variant::danger)) {
                        models_.cancel_download(entry.id);
                    }
                } else if (is_extracting) {
                    ui.set_next_item_width(106.0f);
                    ui.set_next_item_align(halign::right);
                    auto d = ui.disabled_if(true);
                    (void)ui.button("Extracting...", button_variant::standard);
                } else if (is_loading_asr) {
                    ui.set_next_item_width(106.0f);
                    ui.set_next_item_align(halign::right);
                    auto d = ui.disabled_if(true);
                    (void)ui.button("Loading...", button_variant::standard);
                } else if (installed) {
                    const bool has_primary =
                        (entry.kind == core::ModelKind::whisper_asr ||
                         entry.kind == core::ModelKind::local_llm_gguf ||
                         entry.kind == core::ModelKind::silero_vad ||
                         entry.kind == core::ModelKind::tts_model ||
                         entry.kind == core::ModelKind::tts_server ||
                         entry.kind == core::ModelKind::audio_enhancer);
                    if (has_primary) {
                        if (auto br = ui.row({col_weight(1.0f), col_weight(1.0f)}, tokens::space_sm)) {
                            if (entry.kind == core::ModelKind::silero_vad && is_slot_active) {
                                ui.set_next_item_align(halign::stretch);
                                if (p.icon_btn(glyph::refresh, "Reload", button_variant::standard)) { on_use(); }
                            } else if (entry.kind == core::ModelKind::audio_enhancer) {
                                ui.set_next_item_align(halign::stretch);
                                if (p.icon_btn(glyph::check, is_slot_active ? "Enabled" : "Enable",
                                               is_slot_active ? button_variant::standard : button_variant::primary)) {
                                    on_use();
                                }
                            } else {
                                auto d = ui.disabled_if(is_slot_active);
                                ui.set_next_item_align(halign::stretch);
                                if (p.icon_btn(glyph::check, is_slot_active ? "In Use" : "Use", button_variant::primary)) { on_use(); }
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::trash, "Delete", button_variant::danger)) {
                                pending_delete_id_ = entry.id;
                                ui.open_modal("Delete Model");
                            }
                        }
                    } else if (needs_sherpa_tts_upgrade) {
                        if (auto br = ui.row({col_weight(1.0f), col_weight(1.0f)}, tokens::space_sm)) {
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::download, "Upgrade", button_variant::primary)) {
                                coord_.unload_sherpa_runtime();
                                begin_download();
                            }
                            if (ui.item_hovered()) {
                                ui.tooltip("Replace legacy -no-tts-lib runtime with full TTS-enabled Sherpa-ONNX (~8.2 MB)");
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::trash, "Delete", button_variant::danger)) {
                                pending_delete_id_ = entry.id;
                                ui.open_modal("Delete Model");
                            }
                        }
                    } else {
                        ui.set_next_item_width(106.0f);
                        ui.set_next_item_align(halign::right);
                        if (p.icon_btn(glyph::trash, "Delete", button_variant::danger)) {
                            pending_delete_id_ = entry.id;
                            ui.open_modal("Delete Model");
                        }
                    }
                } else {
                    const bool block_sibling_rt = (entry.kind == core::ModelKind::llama_runtime && runtime_dl_busy);
                    ui.set_next_item_width(106.0f);
                    ui.set_next_item_align(halign::right);
                    auto d = ui.disabled_if(is_busy || block_sibling_rt);
                    if (p.icon_btn(glyph::download, "Download", button_variant::primary)) {
                        begin_download();
                    }
                    if (block_sibling_rt && ui.item_hovered()) {
                        ui.tooltip("Wait for or cancel the active llama-server download first");
                    }
                }
            }

            if (show_sep_after) { ui.separator(); }
            ui.pop_id();
        };

        // Voice Activity Detection & Neural Audio Enhancement (compact 1-row default + collapsible Sherpa upgrades)
        if (auto card = p.card("Voice Activity Detection & Neural Audio", glyph::mic)) {
            std::size_t              primary_idx = static_cast<std::size_t>(-1);
            std::vector<std::size_t> optional_audio;
            for (std::size_t i = 0; i < models_.catalog().size(); ++i) {
                const auto& e = models_.catalog()[i];
                if (e.id == "silero-vad-v6") {
                    primary_idx = i;
                } else if (e.kind == core::ModelKind::silero_vad || e.kind == core::ModelKind::audio_enhancer) {
                    optional_audio.push_back(i);
                }
            }
            if (primary_idx != static_cast<std::size_t>(-1)) {
                const auto& e = models_.catalog()[primary_idx];
                draw_model_row(primary_idx, e.id == settings_.active_vad_id, false, {}, true, false, [&] {
                    settings_.active_vad_id = e.id;
                    (void)settings_.save(core::paths::settings_file());
                    coord_.reload_asr_models(true);
                });
            }
            if (!optional_audio.empty() &&
                ui.collapsing_header("Optional Neural Audio Upgrades (TEN VAD, DPDFNet 12 dB, CED Smart Router, GTCRN)")) {
                if (!sherpa_rt_installed) {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_wrapped_colored(pal.warning,
                                            "Install Sherpa-ONNX Audio Runtime in Local Engine Runtimes below to activate TEN VAD, DPDFNet, CED Router, or GTCRN.");
                }
                for (std::size_t k = 0; k < optional_audio.size(); ++k) {
                    const std::size_t idx = optional_audio[k];
                    const auto&       e   = models_.catalog()[idx];
                    bool              act = false;
                    if (e.id == "dpdfnet-baseline") {
                        act = settings_.peer_dpdfnet_enabled && sherpa_rt_installed;
                    } else if (e.id == "ced-mini-tagger") {
                        act = settings_.peer_ced_tagger_enabled && sherpa_rt_installed;
                    } else if (e.kind == core::ModelKind::audio_enhancer) {
                        act = settings_.gtcrn_mic_denoiser && sherpa_rt_installed;
                    } else {
                        act = (e.id == settings_.active_vad_id && sherpa_rt_installed);
                    }
                    draw_model_row(idx, act, false, {}, false, k + 1 < optional_audio.size(), [&] {
                        if (!sherpa_rt_installed) {
                            ui.toast("Sherpa-ONNX Runtime Required",
                                     "Download Sherpa-ONNX Audio Runtime in Local Engine Runtimes below first.",
                                     toast_kind::warning, 4.0f);
                            return;
                        }
                        if (e.id == "dpdfnet-baseline") {
                            settings_.peer_dpdfnet_enabled = !settings_.peer_dpdfnet_enabled;
                            (void)settings_.save(core::paths::settings_file());
                            coord_.reload_asr_models(false);
                        } else if (e.id == "ced-mini-tagger") {
                            settings_.peer_ced_tagger_enabled = !settings_.peer_ced_tagger_enabled;
                            (void)settings_.save(core::paths::settings_file());
                            coord_.reload_asr_models(false);
                        } else if (e.kind == core::ModelKind::audio_enhancer) {
                            settings_.gtcrn_mic_denoiser = !settings_.gtcrn_mic_denoiser;
                            (void)settings_.save(core::paths::settings_file());
                            coord_.reload_asr_models(false);
                        } else {
                            settings_.active_vad_id = e.id;
                            (void)settings_.save(core::paths::settings_file());
                            coord_.reload_asr_models(true);
                        }
                    });
                }
            }
        }

        // Speech-to-Text (S2T) - Fixed-size scrollable card with Search & Filters
        if (auto card = p.card("Speech-to-Text (S2T)", glyph::speaker)) {
            const std::string mic_tab_lbl  = std::format("My Mic ({})", my_lang.short_code);
            const std::string peer_tab_lbl = std::format("VRChat ({})", tg_lang.short_code);

            if (auto r = ui.row({col_weight(1.0f), col_fixed(220.0f)}, tokens::space_sm, valign::center)) {
                ui.set_next_item_width(std::min(260.0f, ui.content_width()));
                (void)ui.segmented("##s2t_slot", {mic_tab_lbl, peer_tab_lbl}, models_s2t_tab_);
                ui.row_next();
                ui.set_next_item_width(-1.0f);
                (void)ui.segmented("##s2t_flt", {"Compatible", "All", "Installed"}, models_s2t_filter_);
            }

            const bool        editing_peer = (models_s2t_tab_ == 1);
            const auto&       slot_lang    = editing_peer ? tg_lang : my_lang;
            const std::string other_lbl    = editing_peer
                ? std::format("On Mic ({})", my_lang.short_code)
                : std::format("On VRChat ({})", tg_lang.short_code);

            const std::string s2t_q = core::text::to_lower_ascii(core::text::trim(models_s2t_search_));
            std::vector<std::size_t> ordered;
            std::size_t              total_s2t = 0;
            for (std::size_t i = 0; i < models_.catalog().size(); ++i) {
                const auto& e = models_.catalog()[i];
                if (e.kind != core::ModelKind::whisper_asr) { continue; }
                ++total_s2t;
                if (models_s2t_filter_ == 0 && !e.supports_language(slot_lang.code)) { continue; }
                if (models_s2t_filter_ == 2 && !models_.is_installed(e.id)) { continue; }
                if (!matches_model_query(e, s2t_q)) { continue; }
                ordered.push_back(i);
            }
            auto rank = [&](std::size_t idx) -> int {
                const auto& e = models_.catalog()[idx];
                if (e.id == slot_lang.recommended_asr_id) { return 0; }
                if (!e.supported_lang.empty() && e.supports_language(slot_lang.code)) { return 1; }
                if (e.supported_lang.empty()) { return 2; }
                return 3;
            };
            std::stable_sort(ordered.begin(), ordered.end(), [&](std::size_t a, std::size_t b) {
                return rank(a) < rank(b);
            });

            if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f)}, tokens::space_sm, valign::center)) {
                ui.set_next_item_width(-1.0f);
                (void)ui.search_input("##s2t_search", models_s2t_search_,
                                      "Search S2T..");
                ui.row_next();
                auto cf = ui.with_font(fonts_.caption);
                ui.set_next_item_align(halign::right);
                ui.text_dim(std::format("{} / {} shown", ordered.size(), total_s2t));
            }

            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(
                    pal.text_dim,
                    std::format("Recommended for {}: {}  ·  Scroll list below.",
                                slot_lang.name, friendly_name(slot_lang.recommended_asr_id)));
            }

            if (auto sc = ui.child("##s2t_scroll_list", {0.0f, k_fixed_list_h}, child_flags::frame)) {
                if (ordered.empty()) {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("No S2T models match the current search or filter.");
                } else {
                    for (std::size_t k = 0; k < ordered.size(); ++k) {
                        const std::size_t idx       = ordered[k];
                        const auto&       e         = models_.catalog()[idx];
                        const bool        on_mic    = (e.id == settings_.active_whisper_id);
                        const bool        on_peer   = (e.id == settings_.effective_peer_asr_id());
                        const bool        slot_act  = editing_peer ? on_peer : on_mic;
                        const bool        other_act = editing_peer ? on_mic : on_peer;
                        const bool        rec       = (e.id == slot_lang.recommended_asr_id);

                        draw_model_row(idx, slot_act, other_act, other_lbl, rec, k + 1 < ordered.size(), [&] {
                            if (e.id.starts_with("sherpa-") && !sherpa_rt_installed) {
                                ui.toast("Sherpa-ONNX Runtime Required",
                                         "Download Sherpa-ONNX Audio Runtime in Local Engine Runtimes below first.",
                                         toast_kind::warning, 4.0f);
                                return;
                            }
                            if (editing_peer) {
                                settings_.active_peer_asr_id = (e.id == settings_.active_whisper_id) ? std::string{} : e.id;
                            } else {
                                if (settings_.active_peer_asr_id.empty() && !e.supports_language(tg_lang.code)) {
                                    if (const auto* prev = models_.find(settings_.active_whisper_id);
                                        prev && prev->supports_language(tg_lang.code)) {
                                        settings_.active_peer_asr_id = settings_.active_whisper_id;
                                    }
                                }
                                settings_.active_whisper_id = e.id;
                                if (settings_.active_peer_asr_id == settings_.active_whisper_id) {
                                    settings_.active_peer_asr_id.clear();
                                }
                            }
                            settings_.save_current_pair_profile();
                            (void)settings_.save(core::paths::settings_file());
                            coord_.reload_asr_models();
                        });
                    }
                }
            }
        }

        // Local Translation Models (GGUF) - Fixed-size scrollable card with Search & Category Filter
        if (auto card = p.card("Local Translation Models (GGUF)", glyph::translate)) {
            const std::string_view rec_llm_id = core::recommended_local_llm_for_pair(my_lang.code, tg_lang.code);
            const std::string      llm_q      = core::text::to_lower_ascii(core::text::trim(models_llm_search_));

            std::vector<std::size_t> llms;
            std::size_t              total_llms = 0;
            for (std::size_t i = 0; i < models_.catalog().size(); ++i) {
                const auto& e = models_.catalog()[i];
                if (e.kind != core::ModelKind::local_llm_gguf) { continue; }
                ++total_llms;
                const bool ded_mt = is_dedicated_mt_model(e.id);
                if (models_llm_filter_ == 1 && !ded_mt) { continue; }
                if (models_llm_filter_ == 2 && ded_mt) { continue; }
                if (models_llm_filter_ == 3 && !models_.is_installed(e.id)) { continue; }
                if (!matches_model_query(e, llm_q)) { continue; }
                llms.push_back(i);
            }
            std::stable_sort(llms.begin(), llms.end(), [&](std::size_t a, std::size_t b) {
                const bool ra = (models_.catalog()[a].id == rec_llm_id);
                const bool rb = (models_.catalog()[b].id == rec_llm_id);
                return ra && !rb;
            });

            if (auto r = ui.row({col_weight(1.0f), col_fixed(276.0f)}, tokens::space_sm, valign::center)) {
                ui.set_next_item_width(-1.0f);
                (void)ui.search_input("##llm_search", models_llm_search_,
                                      "Search GGUF..");
                ui.row_next();
                ui.set_next_item_width(-1.0f);
                (void)ui.segmented("##llm_flt", {"All", "Dedicated MT", "Chat", "Installed"}, models_llm_filter_);
            }

            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(
                    pal.text_dim,
                    std::format("Recommended for {} <-> {}: {}  ·  {}/{} shown",
                                my_lang.name, tg_lang.name, friendly_name(rec_llm_id),
                                llms.size(), total_llms));
            }

            if (auto sc = ui.child("##llm_scroll_list", {0.0f, k_fixed_list_h}, child_flags::frame)) {
                if (llms.empty()) {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("No local translation models match the current search or filter.");
                } else {
                    for (std::size_t k = 0; k < llms.size(); ++k) {
                        const std::size_t idx = llms[k];
                        const auto&       e   = models_.catalog()[idx];
                        const bool        act = (e.id == settings_.active_local_llm_id);
                        const bool        rec = (e.id == rec_llm_id);
                        draw_model_row(idx, act, false, {}, rec, k + 1 < llms.size(), [&] {
                            settings_.active_local_llm_id = e.id;
                            (void)settings_.save(core::paths::settings_file());
                            if (settings_.primary_provider == core::TranslatorProvider::local_llm) {
                                coord_.prewarm_local_llm_async();
                            }
                            ui.toast("Local Translator Updated",
                                     std::format("{} selected for local offline translation", e.name),
                                     toast_kind::success, 3.0f);
                        });
                    }
                }
            }
        }

        // Local Voice / TTS Models (Sherpa-ONNX CPU)
        if (auto card = p.card("Local Voice / TTS Models (Sherpa-ONNX CPU)", glyph::speaker)) {
            const auto& tts_lang = (settings_.tts_direction == 1) ? tg_lang : my_lang;
            std::string rec_tts_id = models_.resolve_tts_model(tts_lang.code, {});
            if (rec_tts_id.empty() && settings_.tts_direction == 2) {
                rec_tts_id = models_.resolve_tts_model(tg_lang.code, {});
            }
            std::string active_tts_id = models_.resolve_tts_model(tts_lang.code, settings_.tts_sherpa_model_id);
            if (!models_.is_tts_runnable(active_tts_id) && settings_.tts_direction == 2) {
                const std::string alt_id = models_.resolve_tts_model(tg_lang.code, settings_.tts_sherpa_model_id);
                if (models_.is_tts_runnable(alt_id)) { active_tts_id = alt_id; }
            }
            const std::string tts_q = core::text::to_lower_ascii(core::text::trim(models_tts_search_));

            auto tts_supports = [&](const core::ModelCatalogEntry& e, std::string_view code) -> bool {
                return e.supports_language(code) || (code == "zh-tw" && e.supports_language("zh"));
            };
            auto tts_compat = [&](const core::ModelCatalogEntry& e) -> bool {
                return tts_supports(e, tts_lang.code) ||
                       (settings_.tts_direction == 2 && tts_supports(e, tg_lang.code));
            };

            std::vector<std::size_t> tts_models;
            std::size_t              total_tts = 0;
            for (std::size_t i = 0; i < models_.catalog().size(); ++i) {
                const auto& e = models_.catalog()[i];
                if (e.kind != core::ModelKind::tts_model) { continue; }
                ++total_tts;
                if (models_tts_filter_ == 0 && !tts_compat(e)) { continue; }
                if (models_tts_filter_ == 2 && !models_.is_installed(e.id)) { continue; }
                if (!matches_model_query(e, tts_q)) { continue; }
                tts_models.push_back(i);
            }
            std::stable_sort(tts_models.begin(), tts_models.end(), [&](std::size_t a, std::size_t b) {
                const auto& ea = models_.catalog()[a];
                const auto& eb = models_.catalog()[b];
                const bool  ra = (ea.id == rec_tts_id);
                const bool  rb = (eb.id == rec_tts_id);
                if (ra != rb) { return ra; }
                const bool ca = tts_compat(ea);
                const bool cb = tts_compat(eb);
                return ca && !cb;
            });

            if (auto r = ui.row({col_weight(1.0f), col_fixed(224.0f)}, tokens::space_sm, valign::center)) {
                ui.set_next_item_width(-1.0f);
                (void)ui.search_input("##tts_search", models_tts_search_, "Search local TTS..");
                ui.row_next();
                ui.set_next_item_width(-1.0f);
                (void)ui.segmented("##tts_flt", {"Compatible", "All", "Installed"}, models_tts_filter_);
            }

            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(
                    pal.text_dim,
                    std::format("Self-contained CPU neural TTS (0 VRAM) · Recommended for {}: {} · {}/{} shown",
                                tts_lang.name, friendly_name(rec_tts_id), tts_models.size(), total_tts));
            }
            if (!models_.sherpa_runtime_has_tts()) {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(
                    pal.warning,
                    models_.is_installed("sherpa-runtime")
                        ? "Installed Sherpa runtime is built with -no-tts. Click Upgrade in Local Engine Runtimes or Auto-Setup in Settings."
                        : "Install Sherpa-ONNX Audio Runtime in Local Engine Runtimes below (or click Auto-Setup in Settings).");
            }

            if (auto sc = ui.child("##tts_scroll_list", {0.0f, k_fixed_list_h}, child_flags::frame)) {
                if (tts_models.empty()) {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_dim("No local TTS models match the current search or filter.");
                } else {
                    for (std::size_t k = 0; k < tts_models.size(); ++k) {
                        const std::size_t idx = tts_models[k];
                        const auto&       e   = models_.catalog()[idx];
                        const bool        act = (settings_.tts_provider == 4) && (e.id == active_tts_id);
                        const bool        rec = (e.id == rec_tts_id);
                        draw_model_row(idx, act, false, {}, rec, k + 1 < tts_models.size(), [&] {
                            if (!models_.is_installed("sherpa-runtime")) {
                                ui.toast("Sherpa-ONNX Runtime Required",
                                         "Download Sherpa-ONNX Audio Runtime in Local Engine Runtimes below first.",
                                         toast_kind::warning, 4.0f);
                                return;
                            }
                            if (!models_.sherpa_runtime_has_tts()) {
                                ui.toast("Sherpa Runtime Upgrade Required",
                                         "Click Upgrade on Sherpa-ONNX Runtime in Local Engine Runtimes below for local TTS.",
                                         toast_kind::warning, 4.0f);
                                return;
                            }
                            if (!tts_compat(e)) {
                                ui.toast("Language Mismatch",
                                         std::format("{} does not support {}. Switch language or choose a compatible model.",
                                                     e.name, tts_lang.name),
                                         toast_kind::warning, 4.0f);
                                return;
                            }
                            settings_.tts_sherpa_model_id = e.id;
                            settings_.tts_provider        = 4;
                            settings_.tts_voice.clear();
                            settings_.save_current_pair_profile();
                            (void)settings_.save(core::paths::settings_file());
                            coord_.sync_language_and_tts();
                            ui.toast("Local TTS Selected",
                                     std::format("{} activated (CPU neural TTS)", e.name),
                                     toast_kind::success, 3.0f);
                        });
                    }
                }
            }
        }

        // Managed Voice Servers (GPU Sidecars)
        if (auto card = p.card("Managed Voice Servers (GPU Sidecars)", glyph::speaker)) {
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(
                    pal.text_dim,
                    "Optional local GPU voice servers with 1-click auto-launch & idle VRAM unload: AivisSpeech (natural Japanese), GPT-SoVITS (anime character cloning), and Fish Speech (zero-shot multilingual cloning).");
            }
            ui.separator();

            std::vector<std::size_t> servers;
            for (std::size_t i = 0; i < models_.catalog().size(); ++i) {
                if (models_.catalog()[i].kind == core::ModelKind::tts_server) {
                    servers.push_back(i);
                }
            }
            for (std::size_t k = 0; k < servers.size(); ++k) {
                const std::size_t idx = servers[k];
                const auto&       e   = models_.catalog()[idx];
                const bool        rec =
                    (sys.recommended_tier == core::HardwareTier::gpu_high && e.recommended_high) ||
                    (sys.recommended_tier == core::HardwareTier::gpu_balanced && e.recommended_balanced) ||
                    (sys.recommended_tier == core::HardwareTier::cpu_light && e.recommended_cpu);
                const bool act =
                    ((e.id == "aivisspeech-engine" && settings_.tts_provider == 2 &&
                      settings_.tts_voicevox_url.find("10101") != std::string::npos) ||
                     (e.id == "voicevox-engine" && settings_.tts_provider == 2 &&
                      settings_.tts_voicevox_url.find("50021") != std::string::npos) ||
                     (e.id == "gptsovits-engine" && settings_.tts_provider == 3 &&
                      core::text::to_lower_ascii(settings_.tts_openai_model) == "gpt-sovits") ||
                     (e.id == "fish-speech-engine" && settings_.tts_provider == 3 &&
                      core::text::to_lower_ascii(settings_.tts_openai_model) == "fish-speech"));
                draw_model_row(idx, act, false, {}, rec, k + 1 < servers.size(), [&] {
                    if (e.id == "aivisspeech-engine") {
                        const std::string exe = models_.aivisspeech_exe_path();
                        if (!exe.empty()) {
                            auto_sync_tts_cable_for_direction();
                            settings_.tts_provider           = 2;
                            settings_.tts_voicevox_url       = "http://127.0.0.1:10101";
                            settings_.tts_voice              = "888753760";
                            settings_.tts_sidecar_enabled    = true;
                            settings_.tts_sidecar_exe        = exe;
                            settings_.tts_sidecar_args       = (sys.gpu_vram_mb >= 2048)
                                ? "--use_gpu --host 127.0.0.1 --port 10101"
                                : "--host 127.0.0.1 --port 10101";
                            settings_.tts_sidecar_health_url = "http://127.0.0.1:10101/version";
                            settings_.save_current_pair_profile();
                            (void)settings_.save(core::paths::settings_file());
                            coord_.sync_language_and_tts();
                            ui.toast("AivisSpeech Activated",
                                     "Managed AivisSpeech GPU sidecar configured on :10101",
                                     toast_kind::success, 3.0f);
                        }
                    } else if (e.id == "voicevox-engine") {
                        const std::string exe = models_.voicevox_exe_path();
                        if (!exe.empty()) {
                            auto_sync_tts_cable_for_direction();
                            settings_.tts_provider           = 2;
                            settings_.tts_voicevox_url       = "http://127.0.0.1:50021";
                            settings_.tts_voice              = "8";
                            settings_.tts_sidecar_enabled    = true;
                            settings_.tts_sidecar_exe        = exe;
                            settings_.tts_sidecar_args       = (sys.gpu_vram_mb >= 2048)
                                ? "--use_gpu --host 127.0.0.1 --port 50021"
                                : "--host 127.0.0.1 --port 50021";
                            settings_.tts_sidecar_health_url = "http://127.0.0.1:50021/version";
                            settings_.save_current_pair_profile();
                            (void)settings_.save(core::paths::settings_file());
                            coord_.sync_language_and_tts();
                            ui.toast("VOICEVOX Activated",
                                     "Managed VOICEVOX ONNX DirectML sidecar configured on :50021",
                                     toast_kind::success, 3.0f);
                        }
                    } else if (e.id == "gptsovits-engine") {
                        const std::string exe  = models_.gptsovits_exe_path();
                        const std::string root = models_.gptsovits_root_dir();
                        if (!exe.empty() && !root.empty()) {
                            auto_sync_tts_cable_for_direction();
                            settings_.tts_provider           = 3;
                            settings_.tts_openai_url         = "http://127.0.0.1:9880/tts";
                            settings_.tts_openai_model       = "gpt-sovits";
                            settings_.tts_voice.clear();
                            settings_.tts_sidecar_enabled    = true;
                            settings_.tts_sidecar_exe        = exe;
                            settings_.tts_sidecar_args       = std::format("\"{}\" -a 127.0.0.1 -p 9880",
                                                                           core::paths::join(root, "api_v2.py"));
                            settings_.tts_sidecar_health_url = "http://127.0.0.1:9880/openapi.json";
                            settings_.save_current_pair_profile();
                            (void)settings_.save(core::paths::settings_file());
                            coord_.sync_language_and_tts();
                            ui.toast("GPT-SoVITS Activated",
                                     "Managed GPT-SoVITS GPU sidecar configured on :9880",
                                     toast_kind::success, 3.0f);
                        }
                    } else if (e.id == "fish-speech-engine") {
                        const std::string exe = models_.fish_speech_exe_path();
                        if (!exe.empty()) {
                            auto_sync_tts_cable_for_direction();
                            settings_.tts_provider           = 3;
                            settings_.tts_openai_url         = "http://127.0.0.1:8080/v1/tts";
                            settings_.tts_openai_model       = "fish-speech";
                            settings_.tts_voice.clear();
                            settings_.tts_sidecar_enabled    = true;
                            settings_.tts_sidecar_exe        = exe;
                            settings_.tts_sidecar_args       =
                                "-m tools.api_server --listen 127.0.0.1:8080 "
                                "--llama-checkpoint-path checkpoints/fish-speech-1.5 "
                                "--decoder-checkpoint-path checkpoints/fish-speech-1.5/firefly-gan-vq-fsq-8x1024-21hz-generator.pth";
                            settings_.tts_sidecar_health_url = "http://127.0.0.1:8080/v1/health";
                            settings_.save_current_pair_profile();
                            (void)settings_.save(core::paths::settings_file());
                            coord_.sync_language_and_tts();
                            ui.toast("Fish Speech Activated",
                                     "Managed Fish Speech 1.5 GPU sidecar configured on :8080",
                                     toast_kind::success, 3.0f);
                        }
                    }
                });
            }
        }

        // Local Engine Runtimes (llama-server & Sherpa-ONNX)
        if (auto card = p.card("Local Engine Runtimes", glyph::desktop)) {
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_wrapped_colored(
                    pal.text_dim,
                    "llama-server powers offline GGUF translators & Qwen3-ASR; Sherpa-ONNX powers local CPU TTS, ASR, TEN VAD & GTCRN denoising.");
            }
            ui.separator();

            std::vector<std::size_t> rts;
            for (std::size_t i = 0; i < models_.catalog().size(); ++i) {
                const auto k = models_.catalog()[i].kind;
                if (k == core::ModelKind::llama_runtime ||
                    k == core::ModelKind::sherpa_runtime) {
                    rts.push_back(i);
                }
            }
            for (std::size_t k = 0; k < rts.size(); ++k) {
                const std::size_t idx = rts[k];
                const auto&       e   = models_.catalog()[idx];
                const bool        rec =
                    (sys.recommended_tier == core::HardwareTier::gpu_high && e.recommended_high) ||
                    (sys.recommended_tier == core::HardwareTier::gpu_balanced && e.recommended_balanced) ||
                    (sys.recommended_tier == core::HardwareTier::cpu_light && e.recommended_cpu);
                draw_model_row(idx, false, false, {}, rec, k + 1 < rts.size(), [] {});
            }
        }
    });
}

} // namespace vrctt::ui
