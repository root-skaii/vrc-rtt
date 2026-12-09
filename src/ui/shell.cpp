#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"
#include "ui/panel.hpp"

#include <algorithm>
#include <format>

namespace vrctt::ui {

using namespace strata;

Shell::Shell(platform::Window&      win,
             platform::HudWindow&   hud,
             const Theme&           theme,
             core::Settings&        settings,
             core::EnvConfig&       env,
             core::Glossary&        glossary,
             core::ModelManager&    models,
             pipeline::Coordinator& coord,
             platform::VrOverlay*   vr_overlay)
    : win_{win}, hud_{hud}, vr_overlay_{vr_overlay}, theme_{theme}, settings_{settings}, env_{env},
      glossary_{glossary}, models_{models}, coord_{coord}
{
    sync_env_buffers_from_config();

    log_buf_.view.show_time = true;
    log_buf_.view.clock     = true;
    log_buf_.view.wrap      = true;

    refresh_audio_devices();
}

void Shell::sync_env_buffers_from_config()
{
    env_dashscope_key_        = env_.dashscope_api_key;
    env_dashscope_region_     = (core::text::to_lower_ascii(env_.dashscope_region) == "cn") ? 1 : 0;
    env_dashscope_mt_model_   = env_.dashscope_mt_model.empty() ? "qwen-mt-flash" : env_.dashscope_mt_model;
    env_dashscope_chat_model_ = env_.dashscope_chat_model.empty() ? "qwen-flash" : env_.dashscope_chat_model;
    env_opencode_key_         = env_.opencode_api_key;
    env_opencode_url_         = env_.opencode_base_url;
    env_opencode_model_       = env_.opencode_model;
    env_custom_url_           = env_.openai_compat_base_url;
    env_custom_key_           = env_.openai_compat_api_key;
    env_custom_model_         = env_.openai_compat_model;
    env_deepl_key_            = env_.deepl_api_key;
}

void Shell::apply_env_buffers_to_config()
{
    env_.dashscope_api_key      = std::string{core::text::trim(env_dashscope_key_)};
    env_.dashscope_region       = (env_dashscope_region_ == 1) ? "cn" : "intl";
    env_.dashscope_mt_model     = std::string{core::text::trim(env_dashscope_mt_model_)};
    env_.dashscope_chat_model   = std::string{core::text::trim(env_dashscope_chat_model_)};
    env_.opencode_api_key       = std::string{core::text::trim(env_opencode_key_)};
    env_.opencode_base_url      = std::string{core::text::trim(env_opencode_url_)};
    env_.opencode_model         = std::string{core::text::trim(env_opencode_model_)};
    env_.openai_compat_api_key  = std::string{core::text::trim(env_custom_key_)};
    env_.openai_compat_base_url = std::string{core::text::trim(env_custom_url_)};
    env_.openai_compat_model    = std::string{core::text::trim(env_custom_model_)};
    env_.deepl_api_key          = std::string{core::text::trim(env_deepl_key_)};
}

void Shell::refresh_audio_devices()
{
    devices_ = audio::enumerate_audio_devices();
    audio::AudioDeviceInfo def_mic{"", "System Default Microphone", settings_.mic_device_id.empty()};
    devices_.capture_devices.insert(devices_.capture_devices.begin(), std::move(def_mic));

    audio::AudioDeviceInfo def_spk{"", "System Default Output", settings_.speaker_device_id.empty()};
    devices_.render_devices.insert(devices_.render_devices.begin(), std::move(def_spk));

    mic_idx_ = 0;
    for (std::size_t i = 0; i < devices_.capture_devices.size(); ++i) {
        if (!settings_.mic_device_id.empty() && devices_.capture_devices[i].id == settings_.mic_device_id) {
            mic_idx_ = static_cast<int>(i);
            break;
        }
    }
    spk_idx_ = 0;
    for (std::size_t i = 0; i < devices_.render_devices.size(); ++i) {
        if (!settings_.speaker_device_id.empty() && devices_.render_devices[i].id == settings_.speaker_device_id) {
            spk_idx_ = static_cast<int>(i);
            break;
        }
    }
}

void Shell::sync_tts_voice_idx()
{
    tts_voice_idx_ = 0;
    for (std::size_t i = 0; i < tts_voices_.size(); ++i) {
        const auto& v = tts_voices_[i];
        if (!settings_.tts_voice.empty() &&
            (v.name == settings_.tts_voice || v.id == settings_.tts_voice)) {
            tts_voice_idx_ = static_cast<int>(i) + 1;
            break;
        }
    }
}

void Shell::refresh_tts_devices()
{
    tts_enum_loaded_ = true;
    tts_voices_      = audio::enumerate_windows_tts_voices();
    tts_voice_labels_.clear();
    tts_voice_labels_.emplace_back("Auto (Match Language)");
    for (const auto& v : tts_voices_) {
        tts_voice_labels_.push_back(v.is_onecore ? std::format("{} [OneCore]", v.name) : v.name);
    }
    sync_tts_voice_idx();

    tts_outputs_ = audio::enumerate_tts_output_devices();
    tts_out_idx_ = 0;
    for (std::size_t i = 0; i < tts_outputs_.size(); ++i) {
        if (!settings_.tts_output_device.empty() && tts_outputs_[i] == settings_.tts_output_device) {
            tts_out_idx_ = static_cast<int>(i);
            break;
        }
    }
}

void Shell::queue_model_download(const core::ModelCatalogEntry& entry)
{
    const std::string id_copy = entry.id;
    const auto        k       = entry.kind;
    (void)models_.start_download(
        id_copy,
        win_.waker(),
        [this, k](std::string finished_id, bool ok) {
            const std::lock_guard lock{finished_dl_mu_};
            finished_downloads_.push_back({std::move(finished_id), k, ok});
        });
}

void Shell::auto_sync_tts_cable_for_direction()
{
    if (!tts_enum_loaded_) { refresh_tts_devices(); }

    const std::string cable = audio::detect_virtual_audio_cable(tts_outputs_);
    if (settings_.tts_direction == 1 || settings_.tts_direction == 2) {
        if ((settings_.tts_output_device.empty() || settings_.tts_output_device == "System Default Audio Output") &&
            !cable.empty()) {
            settings_.tts_output_device = cable;
        }
    } else if (!cable.empty() && settings_.tts_output_device == cable) {
        // Prevent routing Incoming readback into a Virtual Cable feedback loop.
        settings_.tts_output_device.clear();
    }

    tts_out_idx_ = 0;
    for (std::size_t i = 0; i < tts_outputs_.size(); ++i) {
        if (!settings_.tts_output_device.empty() && tts_outputs_[i] == settings_.tts_output_device) {
            tts_out_idx_ = static_cast<int>(i);
            break;
        }
    }
}

void Shell::start_auto_tts_setup()
{
    auto_sync_tts_cable_for_direction();

    const std::string tts_lang = (settings_.tts_direction == 1) ? settings_.target_language : settings_.my_language;
    std::string       rec_id   = models_.resolve_tts_model(tts_lang, {});
    if (rec_id.empty() && settings_.tts_direction == 2) {
        rec_id = models_.resolve_tts_model(settings_.target_language, {});
    }

    const bool need_runtime = !models_.sherpa_runtime_has_tts();
    const bool need_model   = !rec_id.empty() && !models_.is_installed(rec_id);

    if (!need_runtime && !need_model) {
        settings_.tts_provider        = 4;
        settings_.tts_sherpa_model_id.clear();
        settings_.tts_voice.clear();
        pending_auto_tts_activate_ = false;
        pending_auto_tts_model_id_.clear();
        settings_.save_current_pair_profile();
        (void)settings_.save(core::paths::settings_file());
        coord_.sync_language_and_tts();
        return;
    }

    pending_auto_tts_activate_ = true;
    pending_auto_tts_model_id_ = rec_id;

    if (need_runtime) {
        if (models_.is_installed("sherpa-runtime")) {
            coord_.unload_sherpa_runtime();
        }
        if (const auto* rt = models_.find("sherpa-runtime")) {
            queue_model_download(*rt);
        }
    }
    if (need_model) {
        if (const auto* tm = models_.find(rec_id)) {
            queue_model_download(*tm);
        }
    }
    (void)settings_.save(core::paths::settings_file());
}

platform::HitZone Shell::hit_test(vec2 pt) const
{
    return title_bar_.hit_test(pt);
}

void Shell::toggle_mic()
{
    settings_.mic_enabled = !settings_.mic_enabled;
    (void)settings_.save(core::paths::settings_file());
    coord_.apply_audio_and_osc_settings();
}

void Shell::toggle_peer()
{
    settings_.peer_enabled = !settings_.peer_enabled;
    (void)settings_.save(core::paths::settings_file());
    coord_.apply_audio_and_osc_settings();
}

void Shell::toggle_hud()
{
    settings_.show_hud = !settings_.show_hud;
    hud_.set_visible(settings_.show_hud);
    (void)settings_.save(core::paths::settings_file());
}

void Shell::toggle_vr_overlay()
{
    settings_.vr_overlay_enabled = !settings_.vr_overlay_enabled;
    if (vr_overlay_ != nullptr) {
        vr_overlay_->request_reconnect();
        vr_overlay_->mark_dirty();
    }
    (void)settings_.save(core::paths::settings_file());
}

void Shell::toggle_compact()
{
    settings_.live_compact_mode = !settings_.live_compact_mode;
    (void)settings_.save(core::paths::settings_file());
}

void Shell::reconcile_asr_for_languages(std::string_view prev_mic_asr, std::string_view prev_peer_asr)
{
    const auto& ml = core::find_language(settings_.my_language);
    const auto& tl = core::find_language(settings_.target_language);

    const std::string resolved_mic = models_.resolve_asr_model(ml.code, settings_.active_whisper_id, prev_mic_asr);
    if (resolved_mic != settings_.active_whisper_id) {
        core::log::info("ASR", "Adjusted Mic S2T for {} ({} -> {})",
                        ml.short_code, settings_.active_whisper_id, resolved_mic);
        settings_.active_whisper_id = resolved_mic;
    }

    const std::string eff_peer      = settings_.effective_peer_asr_id();
    const std::string resolved_peer = models_.resolve_asr_model(tl.code, eff_peer, prev_peer_asr);
    const std::string next_peer_id  = (resolved_peer == settings_.active_whisper_id) ? std::string{} : resolved_peer;
    if (next_peer_id != settings_.active_peer_asr_id) {
        core::log::info("ASR", "Adjusted VRChat S2T for {} ({} -> {})",
                        tl.short_code, eff_peer, resolved_peer);
        settings_.active_peer_asr_id = next_peer_id;
    }

    settings_.save_current_pair_profile();
    (void)settings_.save(core::paths::settings_file());
    if (tts_enum_loaded_) { sync_tts_voice_idx(); }
    coord_.sync_language_and_tts();
    coord_.reload_asr_models(false);
}

void Shell::select_language_pair(std::string_view my_code, std::string_view tgt_code)
{
    const auto& ml = core::find_language(my_code);
    const auto& tl = core::find_language(tgt_code);
    if (settings_.my_language == ml.code && settings_.target_language == tl.code) { return; }
    const std::string prev_mic_asr  = settings_.active_whisper_id;
    const std::string prev_peer_asr = settings_.effective_peer_asr_id();
    settings_.save_current_pair_profile();
    settings_.my_language     = std::string{ml.code};
    settings_.target_language = std::string{tl.code};
    (void)settings_.apply_pair_profile(ml.code, tl.code);
    reconcile_asr_for_languages(prev_mic_asr, prev_peer_asr);
}

void Shell::swap_languages()
{
    const std::string prev_mic_asr  = settings_.active_whisper_id;
    const std::string prev_peer_asr = settings_.effective_peer_asr_id();
    settings_.save_current_pair_profile();
    std::swap(settings_.my_language, settings_.target_language);
    if (!settings_.apply_pair_profile(settings_.my_language, settings_.target_language)) {
        if (!settings_.active_peer_asr_id.empty()) {
            std::swap(settings_.active_whisper_id, settings_.active_peer_asr_id);
        }
    }
    reconcile_asr_for_languages(prev_peer_asr, prev_mic_asr);
}

void Shell::drain_finished_downloads()
{
    std::vector<FinishedDownload> batch;
    {
        const std::lock_guard lock{finished_dl_mu_};
        batch.swap(finished_downloads_);
    }
    if (batch.empty()) { return; }

    bool reload_asr = false;
    bool reload_tts = false;
    bool save_cfg   = false;
    for (const auto& fd : batch) {
        if (!fd.ok) {
            if (fd.kind == core::ModelKind::sherpa_runtime && models_.is_installed("sherpa-runtime")) {
                reload_asr = true; // Re-mount existing Sherpa runtime if an upgrade download failed
            }
            if (pending_auto_tts_activate_ &&
                (fd.id == "sherpa-runtime" || fd.id == pending_auto_tts_model_id_)) {
                pending_auto_tts_activate_ = false;
                pending_auto_tts_model_id_.clear();
            }
            continue;
        }
        if (fd.kind == core::ModelKind::whisper_asr) {
            if (fd.id.starts_with("sherpa-") && !models_.is_installed("sherpa-runtime")) {
                continue; // Wait until Sherpa-ONNX Runtime is installed before activating
            }
            const auto* entry = models_.find(fd.id);
            const bool  scoped        = entry && !entry->supported_lang.empty();
            const bool  supports_mic  = !entry || entry->supports_language(settings_.my_language);
            const bool  supports_peer = !entry || entry->supports_language(settings_.target_language);
            const bool  for_peer_only = scoped && supports_peer && !supports_mic;
            const bool  for_mic_only  = scoped && supports_mic && !supports_peer;

            if (for_peer_only || (!scoped && models_s2t_tab_ == 1)) {
                settings_.active_peer_asr_id = (fd.id == settings_.active_whisper_id) ? std::string{} : fd.id;
            } else if (for_mic_only) {
                if (settings_.active_peer_asr_id.empty()) {
                    if (const auto* prev = models_.find(settings_.active_whisper_id);
                        prev && prev->supports_language(settings_.target_language)) {
                        settings_.active_peer_asr_id = settings_.active_whisper_id;
                    }
                }
                settings_.active_whisper_id = fd.id;
            } else {
                settings_.active_whisper_id = fd.id;
                if (settings_.active_peer_asr_id == settings_.active_whisper_id) {
                    settings_.active_peer_asr_id.clear();
                }
            }
            settings_.save_current_pair_profile();
            save_cfg   = true;
            reload_asr = true;
        } else if (fd.kind == core::ModelKind::silero_vad) {
            if (fd.id == "ten-vad" && !models_.is_installed("sherpa-runtime")) {
                continue; // Keep Silero active until Sherpa-ONNX Runtime is installed
            }
            settings_.active_vad_id = fd.id;
            save_cfg                = true;
            reload_asr              = true;
        } else if (fd.kind == core::ModelKind::audio_enhancer || fd.kind == core::ModelKind::sherpa_runtime) {
            reload_asr = true;
            reload_tts = true;
        } else if (fd.kind == core::ModelKind::tts_model) {
            if (!pending_auto_tts_activate_) {
                settings_.tts_sherpa_model_id = fd.id;
                settings_.tts_voice.clear();
                if (settings_.tts_provider == 0) {
                    settings_.tts_provider = 4;
                }
                settings_.save_current_pair_profile();
                save_cfg = true;
            }
            reload_tts = true;
        } else if (fd.kind == core::ModelKind::tts_server && fd.id == "aivisspeech-engine") {
            const std::string exe = models_.aivisspeech_exe_path();
            if (!exe.empty()) {
                auto_sync_tts_cable_for_direction();
                settings_.tts_provider           = 2;
                settings_.tts_voicevox_url       = "http://127.0.0.1:10101";
                settings_.tts_voice              = "888753760";
                settings_.tts_sidecar_enabled    = true;
                settings_.tts_sidecar_exe        = exe;
                settings_.tts_sidecar_args       = (coord_.sysinfo().gpu_vram_mb >= 2048)
                    ? "--use_gpu --host 127.0.0.1 --port 10101"
                    : "--host 127.0.0.1 --port 10101";
                settings_.tts_sidecar_health_url = "http://127.0.0.1:10101/version";
                settings_.save_current_pair_profile();
                save_cfg   = true;
                reload_tts = true;
            }
        } else if (fd.kind == core::ModelKind::tts_server && fd.id == "voicevox-engine") {
            const std::string exe = models_.voicevox_exe_path();
            if (!exe.empty()) {
                auto_sync_tts_cable_for_direction();
                settings_.tts_provider           = 2;
                settings_.tts_voicevox_url       = "http://127.0.0.1:50021";
                settings_.tts_voice              = "8"; // Kasukabe Tsumugi - Normal
                settings_.tts_sidecar_enabled    = true;
                settings_.tts_sidecar_exe        = exe;
                settings_.tts_sidecar_args       = (coord_.sysinfo().gpu_vram_mb >= 2048)
                    ? "--use_gpu --host 127.0.0.1 --port 50021"
                    : "--host 127.0.0.1 --port 50021";
                settings_.tts_sidecar_health_url = "http://127.0.0.1:50021/version";
                settings_.save_current_pair_profile();
                save_cfg   = true;
                reload_tts = true;
            }
        } else if (fd.kind == core::ModelKind::tts_server && fd.id == "gptsovits-engine") {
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
                save_cfg   = true;
                reload_tts = true;
            }
        } else if (fd.kind == core::ModelKind::tts_server && fd.id == "fish-speech-engine") {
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
                save_cfg   = true;
                reload_tts = true;
            }
        } else if (fd.kind == core::ModelKind::local_llm_gguf) {
            settings_.active_local_llm_id = fd.id;
            save_cfg                      = true;
        } else if (fd.kind == core::ModelKind::llama_runtime &&
                   (settings_.active_whisper_id.starts_with("qwen3-asr-") ||
                    settings_.effective_peer_asr_id().starts_with("qwen3-asr-"))) {
            reload_asr = true;
        }
    }
    if (pending_auto_tts_activate_ && models_.sherpa_runtime_has_tts() &&
        (pending_auto_tts_model_id_.empty() || models_.is_tts_runnable(pending_auto_tts_model_id_))) {
        pending_auto_tts_activate_ = false;
        pending_auto_tts_model_id_.clear();
        auto_sync_tts_cable_for_direction();
        settings_.tts_provider = 4;
        settings_.tts_sherpa_model_id.clear();
        settings_.tts_voice.clear();
        settings_.save_current_pair_profile();
        save_cfg   = true;
        reload_tts = true;
    }
    if (save_cfg) { (void)settings_.save(core::paths::settings_file()); }
    if (reload_asr) { coord_.reload_asr_models(true); }
    if (reload_tts) { coord_.sync_language_and_tts(); }
}

void Shell::init_gpu_assets(strata::d3d11_renderer& renderer)
{
    (void)flags_.upload(renderer);
}

void Shell::release_gpu_assets(strata::d3d11_renderer* renderer) noexcept
{
    flags_.reset(renderer);
}

bool Shell::draw_language_picker(Painter&         p,
                                 std::string_view id,
                                 std::string_view current_code,
                                 std::string&     selected_code,
                                 bool             show_full_name,
                                 std::string_view tooltip_text)
{
    context&       ui      = p.ui();
    const Palette& pal     = p.pal();
    const auto&    cur     = core::find_language(current_code);
    const std::string pop_id = std::format("{}_pop", id);
    const bool     is_open = ui.popup_open(pop_id);

    const float       h   = ui.frame_height();
    const item_result res = ui.custom_item(id, {0.0f, h});
    const rect        r   = res.bounds;

    const color bg     = is_open ? pal.card : (res.hovered ? theme_.style().widget_hover : pal.raised);
    const color border = is_open ? pal.accent : (res.hovered ? pal.accent.scaled_alpha(0.6f) : theme_.style().widget_border);
    p.dl().rect_filled(r, bg, tokens::radius_sm);
    p.dl().rect_outline(r, border, tokens::radius_sm, 1.0f);

    // Left: crisp 18x12 colored flag
    const rect flag_r = rect::from_size({r.min.x + 8.0f, std::round(r.center().y - 6.0f)}, {18.0f, 12.0f});
    p.draw_flag(flag_r, cur.code, 2.0f);

    // Right: chevron down
    const rect chev_r{{r.max.x - 20.0f, r.min.y}, {r.max.x - 4.0f, r.max.y}};
    p.glyph_center(chev_r, glyph::chevron_d, is_open ? pal.accent_hover : pal.text_dim, p.fonts().tile);

    // Middle: code or full name
    const rect txt_r{{flag_r.max.x + 6.0f, r.min.y}, {chev_r.min.x - 2.0f, r.max.y}};
    const std::string_view lbl = show_full_name ? cur.name : cur.short_code;
    p.text_left(txt_r, lbl, pal.text, show_full_name ? p.fonts().body : p.fonts().bold);

    if (res.hovered && !is_open && !tooltip_text.empty()) {
        ui.tooltip(tooltip_text);
    }
    if (res.pressed) {
        lang_search_.clear();
        focus_lang_search_ = true;
        ui.toggle_popup(pop_id);
    }

    bool changed = false;
    if (auto pop = ui.popup(pop_id, 280.0f)) {
        if (focus_lang_search_) {
            ui.request_text_focus("##lang_q");
            focus_lang_search_ = false;
        }
        ui.set_next_item_width(-1.0f);
        (void)ui.search_input("##lang_q", lang_search_, "Search language or code...");
        const bool enter_pick = ui.item_focused() && ui.input_submitted();

        const std::string q_raw  = std::string{core::text::trim(lang_search_)};
        const std::string q_fold = core::text::to_lower_ascii(q_raw);
        const auto        langs  = core::supported_languages();

        std::vector<std::size_t> matches;
        matches.reserve(langs.size());
        for (std::size_t i = 0; i < langs.size(); ++i) {
            const auto& l = langs[i];
            if (q_raw.empty()) {
                matches.push_back(i);
                continue;
            }
            const bool hit = core::text::to_lower_ascii(l.name).find(q_fold) != std::string::npos ||
                             core::text::to_lower_ascii(l.code).find(q_fold) != std::string::npos ||
                             core::text::to_lower_ascii(l.short_code).find(q_fold) != std::string::npos ||
                             core::text::to_lower_ascii(l.native_name).find(q_fold) != std::string::npos ||
                             l.native_name.find(q_raw) != std::string_view::npos ||
                             l.zh_name.find(q_raw) != std::string_view::npos;
            if (hit) { matches.push_back(i); }
        }

        if (enter_pick && !matches.empty()) {
            selected_code = std::string{langs[matches.front()].code};
            changed       = true;
            ui.close_popup();
        } else if (auto sc = ui.child("##lang_scroll", {0.0f, 248.0f}, child_flags::no_padding)) {
            if (matches.empty()) {
                auto cf = ui.with_font(fonts_.caption);
                ui.text_dim("No matching languages");
            } else {
                for (const std::size_t idx : matches) {
                    const auto& l   = langs[idx];
                    const bool  sel = (l.code == current_code);
                    const item_result row = ui.custom_item(std::format("##li_{}", l.code), {0.0f, 30.0f});
                    const rect        rr  = row.bounds;

                    if (sel) {
                        p.dl().rect_filled(rr, pal.accent_soft, tokens::radius_sm);
                    } else if (row.hovered) {
                        p.dl().rect_filled(rr, pal.hover, tokens::radius_sm);
                    }

                    const rect fr = rect::from_size({rr.min.x + 8.0f, std::round(rr.center().y - 7.0f)}, {21.0f, 14.0f});
                    p.draw_flag(fr, l.code, 2.0f);

                    // Right side: short code (+ check icon when selected)
                    const float code_w = 28.0f;
                    const rect  code_r{{rr.max.x - code_w - 6.0f, rr.min.y}, {rr.max.x - 6.0f, rr.max.y}};
                    p.text_right(code_r, l.short_code, sel ? pal.accent_hover : pal.text_faint, p.fonts().caption);

                    float text_max_x = code_r.min.x - 4.0f;
                    if (sel) {
                        const rect chk_r{{text_max_x - 16.0f, rr.min.y}, {text_max_x, rr.max.y}};
                        p.glyph_center(chk_r, glyph::check, pal.accent_hover, p.fonts().tile);
                        text_max_x = chk_r.min.x - 2.0f;
                    }

                    const std::string label = (l.native_name == l.name)
                        ? std::string{l.name}
                        : std::format("{} · {}", l.name, l.native_name);
                    p.text_left({{fr.max.x + 8.0f, rr.min.y}, {text_max_x, rr.max.y}},
                                label, sel ? pal.text : (row.hovered ? pal.text : pal.text_dim),
                                sel ? p.fonts().bold : p.fonts().body);

                    if (row.pressed) {
                        selected_code = std::string{l.code};
                        changed       = true;
                        ui.close_popup();
                    }
                }
            }
        }
    }
    return changed;
}

void Shell::frame(context& ui)
{
    (void)core::log::drain(log_buf_);
    drain_finished_downloads();
    coord_.poll_global_hotkeys();

    // Drain any pending voice-typing draft into composer cleanly.
    if (std::string draft = coord_.take_voice_draft(); !draft.empty()) {
        if (!compose_input_.empty() && compose_input_.back() != ' ') { compose_input_.push_back(' '); }
        compose_input_ += draft;
        focus_compose_next_ = true;
    }

    const pipeline::PipelineSnapshot snap = coord_.snapshot();
    Painter                          p{ui, theme_, fonts_, &flags_};
    const Palette&                   pal = theme_.pal();
    const Metrics&                   m   = theme_.metrics();
    const vec2                       ds  = ui.display_size();

    // Global window shortcuts (Ctrl+shortcuts work anywhere)
    if (ui.key_pressed(key::m, true, false, false)) { toggle_mic(); }
    if (ui.key_pressed(key::l, true, false, false)) { toggle_peer(); }
    if (ui.key_pressed(key::h, true, false, false)) { toggle_hud(); }
    if (ui.key_pressed(key::h, true, true, false)) {
        settings_.hud_click_through = !settings_.hud_click_through;
        hud_.set_click_through(settings_.hud_click_through);
        (void)settings_.save(core::paths::settings_file());
    }
    if (ui.key_pressed(key::v, true, true, false)) { toggle_vr_overlay(); }
    if (ui.key_pressed(key::d1, true, false, false)) { tab_ = NavTab::live; }
    if (ui.key_pressed(key::d2, true, false, false)) { tab_ = NavTab::providers; }
    if (ui.key_pressed(key::d3, true, false, false)) { tab_ = NavTab::models; }
    if (ui.key_pressed(key::d4, true, false, false)) { tab_ = NavTab::settings; }
    if (ui.key_pressed(key::d5, true, false, false)) { tab_ = NavTab::diagnostics; }

    ui.draw().rect_filled({{0.0f, 0.0f}, ds}, pal.window);

    // 1. Custom Frameless Title Bar
    const rect tb_rect{{0.0f, 0.0f}, {ds.x, m.title_bar}};
    title_bar_.frame(p, win_, settings_, snap, tb_rect, {
        .on_toggle_hud     = [this] { toggle_hud(); },
        .on_toggle_compact = [this] { toggle_compact(); },
    });

    // 2. Left Slim Navigation Rail
    const rect rail_rect{{0.0f, m.title_bar}, {m.rail_width, ds.y}};
    draw_rail(p, rail_rect);

    // 3. Global Live Subsystem Status Bar (always visible across all tabs so users never have to guess).
    // Keep >= 24px because Strata clamps non-docked window pos.y to display.y - 24.
    constexpr float status_bar_h = 30.0f;
    const rect      body_rect{{m.rail_width, m.title_bar}, {ds.x, std::max(m.title_bar, ds.y - status_bar_h)}};
    const rect      status_rect{{m.rail_width, body_rect.max.y}, ds};
    switch (tab_) {
    case NavTab::live:
        draw_live_view(p, snap, body_rect);
        break;
    case NavTab::providers: {
        PanelScope body{ui, "##ws_providers", body_rect, tokens::space_lg, tokens::space_md};
        if (body) { draw_providers_view(p, snap); }
        break;
    }
    case NavTab::models: {
        PanelScope body{ui, "##ws_models", body_rect, tokens::space_lg, tokens::space_md};
        if (body) { draw_models_view(p, snap); }
        break;
    }
    case NavTab::settings:
        draw_glossary_settings_view(p, snap, body_rect);
        break;
    case NavTab::diagnostics: {
        PanelScope body{ui, "##ws_diag", body_rect, tokens::space_lg, tokens::space_md};
        if (body) { draw_diagnostics_view(p, snap); }
        break;
    }
    }

    // Draw the slim bottom live status bar
    if (status_rect.height() >= 18.0f && status_rect.width() >= 160.0f) {
        PanelScope sbar{ui, "##global_status_bar", status_rect};
        p.dl().rect_filled(status_rect, pal.title_bar);
        p.dl().rect_filled({status_rect.min, {status_rect.max.x, status_rect.min.y + 1.0f}}, pal.divider);

        struct StatusChip {
            const char* id;
            std::string label;
            std::string tip;
            color       dot;
            NavTab      target_tab;
            int         target_subtab{-1};
        };

        std::vector<StatusChip> chips;
        chips.reserve(6);

        // S2T status
        {
            const bool asr_ok = (!settings_.mic_enabled || snap.mic_asr_loaded) &&
                                (!settings_.peer_enabled || snap.peer_asr_loaded);
            std::string lbl = snap.whisper_loading ? "S2T: Loading..."
                            : asr_ok               ? std::format("S2T: {}", snap.asr_backend_label.empty() ? "Ready" : snap.asr_backend_label)
                                                   : "S2T: Missing";
            color dc = snap.whisper_loading ? pal.accent_hover : (asr_ok ? pal.success : pal.warning);
            std::string tip = std::format("Mic S2T: {} ({})\nVRChat S2T: {} ({})\nClick to open Models",
                                          snap.mic_asr_loaded ? "Ready" : "Not loaded", snap.mic_asr_backend,
                                          snap.peer_asr_loaded ? "Ready" : "Not loaded", snap.peer_asr_backend);
            chips.push_back({"##sb_s2t", std::move(lbl), std::move(tip), dc, NavTab::models, -1});
        }

        // VAD / Denoiser status
        {
            std::string lbl = snap.ten_vad_loaded ? "VAD: TEN"
                            : snap.silero_loaded  ? "VAD: Silero"
                                                  : "VAD: Missing";
            if (snap.dpdfnet_loaded)    { lbl += "+DPDF"; }
            else if (snap.gtcrn_loaded) { lbl += "+GTCRN"; }
            if (snap.ced_tagger_loaded) { lbl += "+CED"; }
            color dc = snap.silero_loaded ? pal.success : pal.warning;
            std::string tip = std::format("Voice Activity Detection: {}\nDPDFNet 12 dB (Peer): {} · CED Smart Router: {}\nGTCRN (Mic): {}\nClick to open Models",
                                          snap.ten_vad_loaded ? "TEN VAD (16ms)" : (snap.silero_loaded ? "Silero VAD v6" : "Not installed"),
                                          snap.dpdfnet_loaded ? "Active" : "Off",
                                          snap.ced_tagger_loaded ? "Active" : "Off",
                                          snap.gtcrn_loaded ? "Active" : "Off");
            chips.push_back({"##sb_vad", std::move(lbl), std::move(tip), dc, NavTab::models, -1});
        }

        // Translator status
        {
            const std::string prov_name{core::provider_short_name(settings_.primary_provider)};
            const bool is_local = (settings_.primary_provider == core::TranslatorProvider::local_llm);
            std::string lbl = is_local
                ? (snap.local_llm_running ? "MT: Local Running" : "MT: Local Standby")
                : std::format("MT: {}", prov_name);
            color dc = is_local ? (snap.local_llm_running ? pal.success : pal.accent) : pal.success;
            std::string tip = is_local
                ? std::format("Local Translator ({}): {}\nClick to open Providers",
                              settings_.active_local_llm_id,
                              snap.local_llm_running ? "llama-server running" : "Standby (auto-launches on first translation)")
                : std::format("Active Translator: {}\nClick to configure or test in Providers", prov_name);
            chips.push_back({"##sb_mt", std::move(lbl), std::move(tip), dc, NavTab::providers, -1});
        }

        // TTS status
        {
            std::string lbl;
            color       dc = pal.text_dim;
            if (settings_.tts_provider == 0) {
                lbl = "TTS: Off";
            } else if (snap.tts_sidecar_starting) {
                lbl = std::format("TTS: {}", snap.tts_sidecar_status.empty() ? "Starting..." : snap.tts_sidecar_status);
                dc  = pal.accent_hover;
            } else if (snap.tts_local_loading) {
                lbl = "TTS: Loading Model...";
                dc  = pal.accent_hover;
            } else if (snap.tts_speaking) {
                lbl = "TTS: Speaking";
                dc  = pal.success;
            } else if (snap.tts_synthesizing) {
                lbl = "TTS: Synthesizing...";
                dc  = pal.accent_hover;
            } else if (snap.tts_passthrough_active) {
                lbl = "TTS: Paused";
                dc  = pal.warning;
            } else if (!snap.tts_error.empty()) {
                lbl = "TTS: Error";
                dc  = pal.warning;
            } else if (snap.tts_sidecar_running || snap.tts_local_loaded || settings_.tts_provider == 1) {
                lbl = std::format("TTS: {}", snap.tts_backend_label);
                dc  = pal.success;
            } else {
                lbl = std::format("TTS: {} (Standby)", snap.tts_backend_label);
                dc  = pal.text_dim;
            }
            std::string tip = std::format("TTS Status: {}\nSidecar: {}\nClick to open TTS Settings",
                                          snap.tts_status_text,
                                          snap.tts_sidecar_status.empty() ? "Standby" : snap.tts_sidecar_status);
            chips.push_back({"##sb_tts", std::move(lbl), std::move(tip), dc, NavTab::settings, 0});
        }

        // OSC / VRChat status
        {
            std::string lbl = snap.vrchat_running
                ? std::format("VRChat · OSC :{}", snap.osc_active_send_port)
                : std::format("OSC :{}", snap.osc_active_send_port);
            color dc = snap.vrchat_running ? pal.success : pal.text_dim;
            std::string tip = std::format("VRChat: {}\nOSC Send: :{} · Recv: :{}\n{}\nClick to open Settings",
                                          snap.vrchat_running ? (snap.vrchat_muted ? "Running (Muted)" : "Running") : "Not detected",
                                          snap.osc_active_send_port, snap.osc_active_recv_port,
                                          snap.osc_query_summary);
            chips.push_back({"##sb_osc", std::move(lbl), std::move(tip), dc, NavTab::settings, 1});
        }

        // Active downloads
        if (snap.active_downloads > 0) {
            chips.push_back({
                "##sb_dl",
                snap.active_downloads == 1 ? "DL: 1 active..." : std::format("DL: {} active...", snap.active_downloads),
                "Background model/server downloads in progress. Click to open Models.",
                pal.accent_hover,
                NavTab::models,
                -1,
            });
        }

        // Local Audio Flight Recorder live indicator (only shown when explicitly active)
        if (snap.recorder.session_active || snap.recorder.ring_enabled) {
            std::string lbl;
            color       dc = pal.accent;
            if (snap.recorder.session_active) {
                const int sec = static_cast<int>(snap.recorder.session_elapsed_sec);
                lbl = std::format("REC {:02d}:{:02d}", sec / 60, sec % 60);
                dc  = pal.danger;
            } else {
                lbl = std::format("Ring {:.0f}s", snap.recorder.peer_ring_sec);
                dc  = pal.accent;
            }
            const std::string tip = std::format(
                "Local Audio Flight Recorder (100% local)\nSession: {}\nRing Buffer: {:.1f}s peer{}\nDisk: {:.1f} MB ({} clips, {} sessions)\nClick to open Audio Recorder",
                snap.recorder.session_active ? "Recording" : "Off",
                snap.recorder.peer_ring_sec,
                snap.recorder.include_mic ? std::format(" · {:.1f}s mic", snap.recorder.mic_ring_sec) : "",
                snap.recorder.disk_used_mb,
                snap.recorder.incidents_count,
                snap.recorder.sessions_count);
            chips.push_back({"##sb_rec", std::move(lbl), std::move(tip), dc, NavTab::diagnostics, 1});
        }

        // Pre-measure visible chips so the whole row is horizontally and vertically centered in the bar
        constexpr float         chip_gap = 8.0f;
        const float             avail_w  = std::max(0.0f, status_rect.width() - 16.0f);
        std::vector<float>      chip_ws;
        chip_ws.reserve(chips.size());
        float total_w = 0.0f;
        for (std::size_t i = 0; i < chips.size(); ++i) {
            const float gap_before = chip_ws.empty() ? 0.0f : chip_gap;
            const float tw         = std::ceil(p.measure(fonts_.caption, chips[i].label).x);
            const float cw         = std::min(tw + 24.0f, std::max(0.0f, avail_w - total_w - gap_before));
            if (cw < 48.0f) { break; }
            chip_ws.push_back(cw);
            total_w += gap_before + cw;
        }

        const float hit_h  = std::max(16.0f, status_rect.height() - 1.0f);
        const float pill_h = std::min(20.0f, hit_h - 4.0f);
        const float pill_y = std::round(status_rect.min.y + 1.0f + (status_rect.height() - 1.0f - pill_h) * 0.5f);
        float       cur_x  = std::floor(std::max(8.0f, (status_rect.width() - total_w) * 0.5f));

        ui.spacing(0.0f);
        for (std::size_t i = 0; i < chip_ws.size(); ++i) {
            const auto& c  = chips[i];
            const float cw = chip_ws[i];

            if (i > 0) {
                const float sep_x = std::round(status_rect.min.x + cur_x - chip_gap * 0.5f);
                const float sep_y = std::round(pill_y + (pill_h - 10.0f) * 0.5f);
                p.dl().rect_filled({{sep_x, sep_y}, {sep_x + 1.0f, sep_y + 10.0f}}, pal.divider);
            }

            ui.same_line(cur_x);
            const item_result ir   = ui.custom_item(c.id, {cw, hit_h});
            const rect        pill = rect::from_size({ir.bounds.min.x, pill_y}, {cw, pill_h});
            if (ir.hovered) {
                p.dl().rect_filled(pill, pal.hover, tokens::radius_sm);
                ui.tooltip(c.tip);
            }
            p.dl().circle_filled({pill.min.x + 10.0f, pill.center().y}, 3.0f, c.dot);
            p.text_left({{pill.min.x + 17.0f, pill.min.y}, {pill.max.x - 7.0f, pill.max.y}},
                        c.label, ir.hovered ? pal.text : pal.text_dim, fonts_.caption);
            if (ir.pressed) {
                tab_ = c.target_tab;
                if (c.target_subtab >= 0) {
                    if (c.target_tab == NavTab::diagnostics) { diag_subtab_ = c.target_subtab; }
                    else { settings_subtab_ = c.target_subtab; }
                }
            }
            cur_x += cw + chip_gap;
        }
    }

    if (coord_.take_recorder_hotkey_toast()) {
        ui.toast("Saved Incident Clip",
                 "Raw audio + VAD telemetry saved locally in recordings/incidents",
                 toast_kind::success, 3.0f);
    }

    if (pending_delete_recordings_) {
        const int ans = ui.dialog(
            "Delete All Recordings",
            "Permanently delete all local incident clips and continuous session recordings from disk?",
            {"Delete All", "Cancel"});
        if (ans == 1) {
            coord_.delete_all_recordings();
            ui.toast("Recordings Deleted", "All local audio recordings were removed", toast_kind::info, 3.0f);
            pending_delete_recordings_ = false;
        } else if (ans == 2) {
            pending_delete_recordings_ = false;
        }
    }

    // Confirm delete model modal (so accidental clicks never wipe a multi-hundred MB model)
    if (!pending_delete_id_.empty()) {
        const auto* entry = models_.find(pending_delete_id_);
        const std::string msg = entry
            ? std::format("Delete '{}' from disk?\nIt can be re-downloaded anytime.", entry->name)
            : "Delete selected model?";
        const int ans = ui.dialog("Delete Model", msg, {"Delete", "Cancel"});
        if (ans == 1) {
            std::string       err;
            const std::string deleted_id = pending_delete_id_;
            if (coord_.delete_model_safely(deleted_id, &err)) {
                const bool affects_tts =
                    (entry && (entry->kind == core::ModelKind::tts_model || entry->kind == core::ModelKind::tts_server)) ||
                    (deleted_id == settings_.tts_sherpa_model_id) ||
                    (deleted_id == "sherpa-runtime");
                if ((deleted_id == "aivisspeech-engine" ||
                     deleted_id == "voicevox-engine" ||
                     deleted_id == "gptsovits-engine" ||
                     deleted_id == "fish-speech-engine") &&
                    core::text::to_lower_ascii(settings_.tts_sidecar_exe).find(deleted_id) != std::string::npos) {
                    settings_.tts_sidecar_exe.clear();
                    settings_.tts_sidecar_args.clear();
                    settings_.tts_sidecar_health_url.clear();
                    settings_.tts_sidecar_enabled = false;
                }
                settings_.scrub_deleted_asr_model(deleted_id);
                settings_.scrub_deleted_tts_model(deleted_id);
                const bool affects_asr =
                    (deleted_id == settings_.active_whisper_id) ||
                    (deleted_id == settings_.active_peer_asr_id) ||
                    (deleted_id.starts_with("llama-runtime") &&
                     (settings_.active_whisper_id.starts_with("qwen3-asr-") ||
                      settings_.effective_peer_asr_id().starts_with("qwen3-asr-")));
                if (affects_asr) {
                    reconcile_asr_for_languages();
                } else {
                    (void)settings_.save(core::paths::settings_file());
                    if (affects_tts) {
                        coord_.sync_language_and_tts();
                    }
                }
                ui.toast("Deleted", entry ? entry->name : "Model deleted", toast_kind::info, 2.5f);
            } else {
                ui.toast("Delete Failed", err, toast_kind::error, 4.0f);
            }
            pending_delete_id_.clear();
        } else if (ans == 2 || ans == -1) {
            pending_delete_id_.clear();
        }
    }
}

void Shell::draw_rail(Painter& p, const rect& area)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();

    PanelScope rail{ui, "##rail", area, 7.0f, 4.0f};
    p.dl().rect_filled(area, pal.rail);
    p.dl().rect_filled({{area.max.x - 1.0f, area.min.y}, area.max}, pal.divider);

    struct RailItem {
        NavTab           id;
        char32_t         icon;
        std::string_view label;
        std::string_view tip;
    };

    const RailItem items[] = {
        {NavTab::live,        glyph::chat,        "Live",     "Live Conversation (Ctrl+1)"},
        {NavTab::providers,   glyph::globe,       "Engines",  "Translation Providers & API Keys (Ctrl+2)"},
        {NavTab::models,      glyph::models,      "Models",   "Local Speech & GGUF Models (Ctrl+3)"},
        {NavTab::settings,    glyph::settings,    "Settings", "Audio, VRChat, HUD & Glossary (Ctrl+4)"},
        {NavTab::diagnostics, glyph::diagnostics, "Logs",     "Latency Telemetry & Logs (Ctrl+5)"},
    };

    const bool dl_busy = !models_.active_downloads().empty();

    for (const auto& item : items) {
        const bool        active = (tab_ == item.id);
        const std::string id_str = std::format("##rail_{}", static_cast<int>(item.id));
        const item_result res    = ui.custom_item(id_str, {44.0f, 44.0f});
        const rect        box    = res.bounds;

        if (active) {
            p.dl().rect_filled(box, pal.accent_soft, tokens::radius_md);
            p.dl().rect_filled({{area.min.x + 1.5f, box.min.y + 10.0f}, {area.min.x + 4.0f, box.max.y - 10.0f}},
                               pal.accent, 1.25f);
        } else if (res.hovered) {
            p.dl().rect_filled(box, res.held ? pal.pressed : pal.hover, tokens::radius_md);
        }

        const rect icon_r{{box.min.x, box.min.y + 5.0f}, {box.max.x, box.min.y + 25.0f}};
        p.glyph_center(icon_r, item.icon, active ? pal.accent_hover : (res.hovered ? pal.text : pal.text_dim));

        const rect lbl_r{{box.min.x, box.min.y + 25.0f}, {box.max.x, box.max.y - 4.0f}};
        p.text_center(lbl_r, item.label, active ? pal.accent_hover : (res.hovered ? pal.text : pal.text_dim), fonts_.caption);

        if (item.id == NavTab::models && dl_busy) {
            p.dl().circle_filled({box.max.x - 7.0f, box.min.y + 7.0f}, 3.0f, pal.warning);
        }

        if (res.hovered) { ui.tooltip(item.tip); }
        if (res.pressed) { tab_ = item.id; }
    }
}

} // namespace vrctt::ui
