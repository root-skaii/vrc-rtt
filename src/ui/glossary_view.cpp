#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"
#include "ui/panel.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <format>

namespace vrctt::ui {

using namespace strata;

void Shell::draw_glossary_settings_view(Painter& p, const pipeline::PipelineSnapshot& snap, const rect& area)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();
    const auto&    my_lang  = core::find_language(settings_.my_language);
    const auto&    tgt_lang = core::find_language(settings_.target_language);

    const float header_h = ui.frame_height() + tokens::space_lg * 2.0f;
    const rect  top_r{area.min, {area.max.x, std::min(area.max.y, area.min.y + header_h)}};
    const rect  body_r{{area.min.x, top_r.max.y}, area.max};

    // Static top 3-tab bar (never scrolls away)
    {
        PanelScope hdr{ui, "##settings_top", top_r, tokens::space_lg, tokens::space_sm};
        if (hdr) {
            p.centered_column(tokens::max_page_col, [&] {
                ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                (void)ui.segmented("##settings_subtab", {"Audio & VRChat", "Translation & OSC", "Glossary & Filter"}, settings_subtab_);
            });
        }
    }

    // Single scrollable settings body panel
    PanelScope body{ui, "##ws_settings", body_r, tokens::space_lg, tokens::space_md};
    if (body) {
        p.centered_column(tokens::max_page_col, [&] {
            if (settings_subtab_ == 0) {
                // Sub-tab 1: Microphone & Direct VRChat.exe Process Audio
                if (auto c = p.card(std::format("Your Microphone ({} -> {})", my_lang.short_code, tgt_lang.short_code), glyph::mic)) {
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Microphone Input Device");
                    }
                    if (auto r = ui.row({col_weight(1.0f), col_fixed(156.0f)}, tokens::space_md)) {
                        ui.set_next_item_width(-1.0f);
                        if (ui.combo("##mic_combo", mic_idx_,
                                     item_list{devices_.capture_devices, &audio::AudioDeviceInfo::name})) {
                            if (mic_idx_ >= 0 && mic_idx_ < static_cast<int>(devices_.capture_devices.size())) {
                                settings_.mic_device_id = devices_.capture_devices[static_cast<std::size_t>(mic_idx_)].id;
                                (void)settings_.save(core::paths::settings_file());
                                coord_.apply_audio_and_osc_settings();
                            }
                        }
                        ui.row_next();
                        ui.set_next_item_align(halign::stretch);
                        if (p.icon_btn(glyph::refresh, "Refresh Devices", button_variant::outline)) {
                            refresh_audio_devices();
                        }
                    }

                    int mic_mode_idx = static_cast<int>(settings_.mic_mode);
                    ui.set_next_item_width(std::min(380.0f, ui.content_width()));
                    if (ui.segmented("##mic_mode", {"Voice Auto (VAD)", "Push-to-Talk", "Push-to-Mute"}, mic_mode_idx)) {
                        settings_.mic_mode = static_cast<core::MicCaptureMode>(mic_mode_idx);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (settings_.mic_mode != core::MicCaptureMode::voice_activity) {
                        ui.set_next_item_width(std::min(380.0f, ui.content_width()));
                        if (ui.hotkey_chord("PTT / Mute Key (works inside VRChat)", settings_.ptt_chord)) {
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }

                    if (ui.toggle("Auto-pause Mic when muted inside VRChat", settings_.sync_vrchat_mute)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    ui.separator();
                    // Live Mic Input Meter + Silero VAD Sensitivity right together for easy tuning!
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_colored(snap.mic_speaking ? pal.success : pal.text_dim,
                                        snap.mic_speaking ? "Live Mic Level · Speech Detected (VAD Gate Open)"
                                                          : "Live Mic Level · Idle (speak to check gain & gate)");
                    }
                    {
                        const item_result mslot = ui.custom_item("##cfg_mic_meter", {0.0f, 14.0f});
                        const rect        bar   = mslot.bounds;
                        const float       norm  = std::clamp(std::sqrt(std::max(0.0f, snap.mic_rms)) * 2.2f, 0.0f, 1.0f);
                        const float       anim  = ui.animate("##cfg_mic_meter_v", norm, 20.0f);
                        p.dl().rect_filled(bar, pal.raised, 4.0f);
                        p.dl().rect_outline(bar, pal.border, 4.0f, 1.0f);
                        if (anim > 0.01f && settings_.mic_enabled) {
                            const rect fill{{bar.min.x + 1.0f, bar.min.y + 1.0f},
                                            {bar.min.x + 1.0f + (bar.width() - 2.0f) * anim, bar.max.y - 1.0f}};
                            p.dl().rect_filled(fill, snap.mic_speaking ? pal.success : pal.accent, 3.0f);
                        }
                        const float gate_t = std::clamp((settings_.vad_threshold - 0.15f) / 0.75f, 0.05f, 0.95f);
                        const float gx     = std::round(bar.min.x + bar.width() * gate_t);
                        p.dl().rect_filled({{gx - 1.0f, bar.min.y - 1.0f}, {gx + 1.0f, bar.max.y + 1.0f}},
                                           pal.warning, 1.0f);
                    }

                    bool commit_mic = false;
                    (void)ui.slider("Mic Gain", settings_.mic_gain, 0.2f, 3.0f);
                    commit_mic |= ui.item_deactivated_after_edit();
                    (void)ui.slider("Mic VAD Sensitivity (yellow marker)", settings_.vad_threshold, 0.20f, 0.85f);
                    commit_mic |= ui.item_deactivated_after_edit();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Mic Noise Suppression");
                    }
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##mic_ns", {"Off", "HPF 85Hz", "Standard", "Strong"}, settings_.mic_noise_suppression)) {
                        commit_mic = true;
                    }
                    if (ui.toggle("GTCRN Neural Mic Denoiser (optional heavy denoiser for noisy mics; adds ~0.09x RTF CPU)",
                                  settings_.gtcrn_mic_denoiser)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.reload_asr_models(false);
                    }
                    if (ui.toggle("Echo Guard (blocks VRChat audio from bleeding into your mic)",
                                  settings_.echo_guard_enabled)) {
                        commit_mic = true;
                    }
                    if (settings_.echo_guard_enabled) {
                        (void)ui.slider("Echo Guard Boost", settings_.echo_guard_boost, 0.05f, 0.50f);
                        commit_mic |= ui.item_deactivated_after_edit();
                    }
                    if (commit_mic) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }
                }

                if (auto c = p.card(std::format("Direct VRChat Audio Capture ({} -> {})", tgt_lang.short_code, my_lang.short_code), glyph::speaker)) {
                    const bool proc_ok = coord_.sysinfo().supports_process_loopback;
                    if (proc_ok) {
                        ui.text_wrapped_colored(snap.peer_process_loopback ? pal.success : pal.accent_hover,
                                                snap.peer_process_loopback
                                                    ? std::format("Process Isolation Active: capturing only {}", snap.peer_status)
                                                    : std::format("Process Isolation Ready: {}", snap.peer_status));
                        ui.text_wrapped_colored(
                            pal.text_dim,
                            "Captures sound directly from the target app so Discord, browsers, and music do not interrupt.");
                    } else {
                        ui.text_wrapped_colored(
                            pal.warning,
                            "Windows 10 2004+ (updated) or Windows 11 is required for per-process isolation; using device capture.");
                    }

                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_colored(snap.peer_speaking ? pal.peer_accent : pal.text_dim,
                                        snap.peer_speaking ? "Live VRChat Audio · Hearing Voices"
                                                           : "Live VRChat Audio · Idle");
                    }
                    {
                        const item_result pslot = ui.custom_item("##cfg_peer_meter", {0.0f, 12.0f});
                        const rect        bar   = pslot.bounds;
                        const float       norm  = std::clamp(std::sqrt(std::max(0.0f, snap.peer_rms)) * 2.2f, 0.0f, 1.0f);
                        const float       anim  = ui.animate("##cfg_peer_meter_v", norm, 20.0f);
                        p.dl().rect_filled(bar, pal.raised, 4.0f);
                        p.dl().rect_outline(bar, pal.border, 4.0f, 1.0f);
                        if (anim > 0.01f && settings_.peer_enabled) {
                            const rect fill{{bar.min.x + 1.0f, bar.min.y + 1.0f},
                                            {bar.min.x + 1.0f + (bar.width() - 2.0f) * anim, bar.max.y - 1.0f}};
                            p.dl().rect_filled(fill, snap.peer_speaking ? pal.success : pal.peer_accent, 3.0f);
                        }
                        const float gate_t = std::clamp((settings_.peer_vad_threshold - 0.15f) / 0.75f, 0.05f, 0.95f);
                        const float gx     = std::round(bar.min.x + bar.width() * gate_t);
                        p.dl().rect_filled({{gx - 1.0f, bar.min.y - 1.0f}, {gx + 1.0f, bar.max.y + 1.0f}},
                                           pal.warning, 1.0f);
                    }

                    bool commit_peer = false;
                    (void)ui.slider("VRChat Audio Gain", settings_.peer_gain, 0.2f, 3.5f);
                    commit_peer |= ui.item_deactivated_after_edit();
                    (void)ui.slider("VRChat VAD Sensitivity (yellow marker)", settings_.peer_vad_threshold, 0.20f, 0.85f);
                    commit_peer |= ui.item_deactivated_after_edit();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("VRChat Audio Noise Suppression");
                    }
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##peer_ns", {"Off", "HPF 85Hz", "Standard", "Strong"}, settings_.peer_noise_suppression)) {
                        commit_peer = true;
                    }
                    if (ui.toggle("Auto-detect incoming VRChat language (multilingual lobbies; skips own language)",
                                  settings_.peer_auto_detect_lang)) {
                        commit_peer = true;
                    }
                    if (commit_peer) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    ui.set_next_item_width(std::min(260.0f, ui.content_width()));
                    (void)ui.input_text("Target Process Executable##target_proc", settings_.target_process_name, "VRChat.exe");
                    if (ui.item_deactivated_after_edit()) {
                        if (core::text::trim(settings_.target_process_name).empty()) {
                            settings_.target_process_name = "VRChat.exe";
                        }
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    if (ui.toggle("Use GPU for Speech Recognition", settings_.whisper_use_gpu)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.reload_asr_models();
                    }
                    if (ui.toggle("Show live partial words while speaking", settings_.live_partial_preview)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }
                }

                if (auto c = p.card("Performance & VRChat Low-Lag Optimization", glyph::speed)) {
                    bool save_perf   = false;
                    bool apply_audio = false;
                    bool reload_asr  = false;
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Performance Profile (balances speed vs. VRChat smoothness)");
                    }
                    int prof_idx = std::clamp(settings_.perf_profile, 0, 2);
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##perf_prof", {"Balanced", "VRChat Low-Lag", "Max Speed"}, prof_idx)) {
                        settings_.apply_performance_profile(prof_idx, coord_.sysinfo().cpu_threads);
                        save_perf   = true;
                        apply_audio = true;
                        reload_asr  = true;
                    }

                    if (ui.toggle("Dynamic Speech Window (optional ~2x faster on CPU; may repeat on short Whisper clips)",
                                  settings_.whisper_dynamic_ctx)) {
                        save_perf = true;
                    }
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Speech Recognition Quality (higher improves muffled voices)");
                    }
                    int beam_idx = std::clamp(settings_.whisper_beam_size - 1, 0, 2);
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##asr_beam", {"Fast", "Balanced", "High Accuracy"}, beam_idx)) {
                        settings_.whisper_beam_size = beam_idx + 1;
                        save_perf                   = true;
                    }
                    if (ui.toggle("Rolling Speech Context (optional topic priming; may skip repeated opening phrases)",
                                  settings_.asr_rolling_context)) {
                        save_perf = true;
                    }
                    if (ui.toggle("Pause live previews while target app is running (fewer GPU/CPU spikes)",
                                  settings_.pause_partials_in_vrchat)) {
                        save_perf = true;
                    }
                    if (ui.toggle("Low-Priority AI Workers (keeps VRChat smooth)",
                                  settings_.low_priority_ai)) {
                        save_perf  = true;
                        reload_asr = true;
                    }
                    if (ui.toggle("Leave 1 CPU Core Free (reduces audio & game stutter)",
                                  settings_.reserve_vrchat_cores)) {
                        save_perf  = true;
                        reload_asr = true;
                    }

                    const auto& gpus = coord_.sysinfo().gpus;
                    if (!gpus.empty()) {
                        std::vector<std::string> gpu_labels;
                        gpu_labels.reserve(gpus.size() + 1);
                        gpu_labels.emplace_back("Auto (Default GPU)");
                        for (const auto& g : gpus) {
                            gpu_labels.push_back(std::format("GPU #{}: {} ({} MB{})",
                                                             g.index, g.name, g.vram_mb,
                                                             g.is_igpu ? " · iGPU" : ""));
                        }
                        const item_list gpu_items{gpu_labels};
                        int s2t_gpu_idx = std::clamp(settings_.whisper_gpu_device + 1, 0, static_cast<int>(gpus.size()));
                        int llm_gpu_idx = std::clamp(settings_.local_llm_gpu_device + 1, 0, static_cast<int>(gpus.size()));

                        if (auto r = ui.row({col_weight(1.0f), col_weight(1.0f)}, tokens::space_md)) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("S2T GPU Device");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##s2t_gpu_dev", s2t_gpu_idx, gpu_items)) {
                                settings_.whisper_gpu_device = s2t_gpu_idx - 1;
                                save_perf  = true;
                                reload_asr = true;
                            }
                            ui.row_next();
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Local LLM GPU Device");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##llm_gpu_dev", llm_gpu_idx, gpu_items)) {
                                settings_.local_llm_gpu_device = llm_gpu_idx - 1;
                                save_perf = true;
                            }
                        }
                    }

                    const int max_t = std::clamp(static_cast<int>(coord_.sysinfo().cpu_threads), 2, 16);
                    (void)ui.slider("Speech Recognition CPU Threads", settings_.whisper_threads, 1, max_t);
                    save_perf |= ui.item_deactivated_after_edit();
                    (void)ui.slider("Local Runtime CPU Threads", settings_.local_llm_threads, 1, max_t);
                    if (ui.item_deactivated_after_edit()) {
                        save_perf  = true;
                        reload_asr = true;
                    }
                    (void)ui.slider("Auto-Unload Idle Local Model (min · 0 = Never)", settings_.local_llm_idle_unload_min, 0, 30);
                    save_perf |= ui.item_deactivated_after_edit();

                    if (save_perf) { (void)settings_.save(core::paths::settings_file()); }
                    if (apply_audio) { coord_.apply_audio_and_osc_settings(); }
                    if (reload_asr) { coord_.reload_asr_models(); }
                }

                if (auto c = p.card("Advanced Audio & Fallback", glyph::sliders)) {
                    if (ui.collapsing_header("Phrase Pause Timing & Optional Speaker Fallback")) {
                        bool commit_pause = false;
                        (void)ui.slider("Mic Phrase Pause End (ms)", settings_.vad_min_silence_ms, 180, 1200);
                        commit_pause |= ui.item_deactivated_after_edit();
                        (void)ui.slider("VRChat Pause Patience (ms · bridges voice dropouts)",
                                        settings_.peer_vad_min_silence_ms, 180, 1500);
                        commit_pause |= ui.item_deactivated_after_edit();
                        if (ui.toggle("Adaptive Fast Endpointing (optional ~30% faster on <1.8s replies; may split brief pauses)",
                                      settings_.adaptive_endpoint)) {
                            commit_pause = true;
                        }
                        if (commit_pause) {
                            (void)settings_.save(core::paths::settings_file());
                            coord_.apply_audio_and_osc_settings();
                        }

                        ui.separator();
                        if (ui.toggle("Fallback to System Speakers when target app is closed",
                                      settings_.allow_speaker_fallback)) {
                            (void)settings_.save(core::paths::settings_file());
                            coord_.apply_audio_and_osc_settings();
                        }
                        if (settings_.allow_speaker_fallback || !coord_.sysinfo().supports_process_loopback) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Fallback Playback Device");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##spk_combo", spk_idx_,
                                         item_list{devices_.render_devices, &audio::AudioDeviceInfo::name})) {
                                if (spk_idx_ >= 0 && spk_idx_ < static_cast<int>(devices_.render_devices.size())) {
                                    settings_.speaker_device_id = devices_.render_devices[static_cast<std::size_t>(spk_idx_)].id;
                                    (void)settings_.save(core::paths::settings_file());
                                    coord_.apply_audio_and_osc_settings();
                                }
                            }
                        }
                    }
                }
            } else if (settings_subtab_ == 1) {
                // Sub-tab 2: Translation Behavior, VRChat OSC & Mini-HUD
                if (auto c = p.card("Translation & VRChat Chatbox", glyph::translate)) {
                    int fmt_idx = static_cast<int>(settings_.chatbox_format);
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("VRChat Chatbox Output Format");
                    }
                    const std::string fmt_only = std::format("{} Only", tgt_lang.name);
                    const std::string fmt_both = std::format("{} + {}", tgt_lang.name, my_lang.name);
                    ui.set_next_item_width(std::min(340.0f, ui.content_width()));
                    if (ui.segmented("##cfg_fmt", {fmt_only, fmt_both}, fmt_idx)) {
                        settings_.chatbox_format = static_cast<core::ChatboxFormat>(fmt_idx);
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                    }

                    int gen_idx = static_cast<int>(settings_.gender);
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Your Speaker Gender (for grammatical agreement & nuance)");
                    }
                    ui.set_next_item_width(std::min(300.0f, ui.content_width()));
                    if (ui.segmented("##gender_seg", {"Neutral", "Male", "Female"}, gen_idx)) {
                        settings_.gender = static_cast<core::SpeakerGender>(gen_idx);
                        (void)settings_.save(core::paths::settings_file());
                    }

                    (void)ui.slider("Conversation Context Window (turns)", settings_.context_turns, 0, 12);
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    const std::string back_chk_lbl = tgt_lang.needs_romanization
                        ? std::format("Show romanization + {} back-check on outgoing {} -> {}",
                                      my_lang.name, my_lang.short_code, tgt_lang.short_code)
                        : std::format("Show {} meaning back-check on outgoing {} -> {}",
                                      my_lang.name, my_lang.short_code, tgt_lang.short_code);
                    if (ui.toggle(back_chk_lbl, settings_.show_back_check)) {
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Per-Language-Pair Profiles (remember Tone, Format, S2T & TTS voice per pair)",
                                  settings_.per_pair_profiles)) {
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("OSCQuery Auto-Discovery (auto-connects alongside other OSC apps)",
                                  settings_.osc_query_enabled)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }
                    if (ui.toggle("Send VRChat typing indicator (...) while speaking", settings_.osc_typing_indicator)) {
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Play VRChat chatbox notification sound", settings_.osc_play_sfx)) {
                        (void)settings_.save(core::paths::settings_file());
                    }
                    (void)ui.slider("Auto-clear VRChat Chatbox after silence (sec · 0 = Off)",
                                    settings_.osc_auto_clear_sec, 0, 60);
                    if (ui.item_deactivated_after_edit()) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    ui.separator();
                    if (ui.toggle("Use custom System Prompt override", settings_.use_custom_prompt)) {
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (settings_.use_custom_prompt) {
                        if (ui.input_multiline("##custom_prompt", settings_.custom_system_prompt, {0.0f, 110.0f},
                                               input_flags::none, "Custom translator system prompt...")) {
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }
                }

                if (auto c = p.card("Voice Readback / TTS (Optional)", glyph::speaker)) {
                    bool commit_tts = false;
                    if (!tts_enum_loaded_) { refresh_tts_devices(); }

                    const auto&       active_tts_lang = (settings_.tts_direction == 1) ? tgt_lang : my_lang;
                    const std::string resolved_tts_id = models_.resolve_tts_model(active_tts_lang.code, settings_.tts_sherpa_model_id);
                    const std::string rec_tts_id      = models_.resolve_tts_model(active_tts_lang.code, {});
                    const std::string vac_name        = audio::detect_virtual_audio_cable(tts_outputs_);

                    auto draw_output_device_picker = [&](bool show_route_btn) {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_dim((settings_.tts_direction == 1 || settings_.tts_direction == 2)
                                            ? "Virtual Mic / Playback Output Device"
                                            : "Playback Output Device");
                        }
                        if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f)}, tokens::space_sm, valign::center)) {
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##tts_out_dev", tts_out_idx_, item_list{tts_outputs_})) {
                                if (tts_out_idx_ <= 0 || tts_out_idx_ >= static_cast<int>(tts_outputs_.size())) {
                                    settings_.tts_output_device.clear();
                                } else {
                                    settings_.tts_output_device = tts_outputs_[static_cast<std::size_t>(tts_out_idx_)];
                                }
                                commit_tts = true;
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::refresh, "Refresh", button_variant::outline)) {
                                refresh_tts_devices();
                            }
                        }
                        if (show_route_btn && (settings_.tts_direction == 1 || settings_.tts_direction == 2) &&
                            settings_.tts_output_device.empty() && !vac_name.empty()) {
                            if (ui.button(std::format("Route Outgoing TTS via {}", vac_name), button_variant::outline)) {
                                settings_.tts_output_device = vac_name;
                                for (std::size_t i = 0; i < tts_outputs_.size(); ++i) {
                                    if (tts_outputs_[i] == vac_name) { tts_out_idx_ = static_cast<int>(i); break; }
                                }
                                commit_tts = true;
                            }
                        }
                    };

                    auto draw_sherpa_speaker_picker = [&](bool allow_manual_fallback) {
                        if (!snap.tts_sherpa_speakers.empty()) {
                            tts_sherpa_spk_idx_ = std::clamp(
                                audio::parse_speaker_id_or_default(settings_.tts_voice, 0),
                                0,
                                static_cast<int>(snap.tts_sherpa_speakers.size()) - 1);
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Voice / Speaker Style");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##tts_sh_spk", tts_sherpa_spk_idx_, item_list{snap.tts_sherpa_speakers})) {
                                settings_.tts_voice = std::to_string(tts_sherpa_spk_idx_);
                                commit_tts = true;
                            }
                        } else if (allow_manual_fallback) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Speaker ID (numeric, e.g. 0)");
                            }
                            ui.set_next_item_width(-1.0f);
                            (void)ui.input_text("##tts_sh_sid", settings_.tts_voice, "0");
                            commit_tts |= ui.item_deactivated_after_edit();
                        }
                    };

                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Setup Experience");
                    }
                    ui.set_next_item_width(std::min(340.0f, ui.content_width()));
                    if (ui.segmented("##tts_mode", {"Auto (Simple)", "Custom (Advanced)"}, settings_.tts_setup_mode)) {
                        if (settings_.tts_setup_mode == 0) {
                            settings_.tts_sherpa_model_id.clear();
                            auto_sync_tts_cable_for_direction();
                        }
                        commit_tts = true;
                    }

                    if (settings_.tts_setup_mode == 0) {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(
                                pal.text_dim,
                                "Zero-config local neural TTS (0 VRAM). Picks the best voice pack for your language pair and routes outgoing speech to your Virtual Audio Cable automatically.");
                        }

                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(
                                pal.text_dim,
                                "Speak Direction (Incoming = heard audio -> you · Outgoing = translated mic -> output)");
                        }
                        ui.set_next_item_width(std::min(360.0f, ui.content_width()));
                        if (ui.segmented("##tts_dir_simple", {"Incoming", "Outgoing", "Both"}, settings_.tts_direction)) {
                            auto_sync_tts_cable_for_direction();
                            commit_tts = true;
                        }

                        const bool rt_ok    = models_.sherpa_runtime_has_tts();
                        const bool model_ok = !rec_tts_id.empty() && models_.is_installed(rec_tts_id);
                        const auto dl_rt    = models_.status_for("sherpa-runtime");
                        const auto dl_mod   = rec_tts_id.empty() ? core::ActiveDownloadSnapshot{} : models_.status_for(rec_tts_id);
                        const bool dl_rt_busy = (dl_rt.state == core::DownloadState::downloading ||
                                                 dl_rt.state == core::DownloadState::extracting);
                        const bool dl_m_busy  = (dl_mod.state == core::DownloadState::downloading ||
                                                 dl_mod.state == core::DownloadState::extracting);
                        const bool dl_busy    = dl_rt_busy || dl_m_busy;

                        const auto* rec_entry = models_.find(rec_tts_id);
                        const std::string rec_name = rec_entry ? rec_entry->name : rec_tts_id;

                        if (settings_.tts_direction == 1 || settings_.tts_direction == 2) {
                            if (!vac_name.empty()) {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.success,
                                    std::format("Virtual Mic Ready: {} (select the matching Cable Output as your mic in your voice app or game)",
                                                vac_name));
                            } else {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.warning,
                                    "No Virtual Audio Cable detected. Install free VB-Cable so other voice apps or games can hear your translated outgoing speech.");
                                if (auto h = ui.hstack("##tts_vbc_row", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (p.icon_btn(glyph::globe, "Get VB-Cable", button_variant::outline)) {
                                        ::ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
                                    }
                                    if (p.icon_btn(glyph::refresh, "Refresh Audio", button_variant::subtle)) {
                                        refresh_tts_devices();
                                        auto_sync_tts_cable_for_direction();
                                    }
                                }
                            }
                        }

                        draw_output_device_picker(true);

                        if (dl_busy) {
                            std::uint64_t done_b  = 0;
                            std::uint64_t total_b = 0;
                            if (dl_rt_busy) {
                                done_b  += dl_rt.bytes_done;
                                total_b += (dl_rt.bytes_total > 0) ? dl_rt.bytes_total : 8500000ULL;
                            }
                            if (dl_m_busy) {
                                done_b  += dl_mod.bytes_done;
                                total_b += (dl_mod.bytes_total > 0) ? dl_mod.bytes_total : (rec_entry ? rec_entry->expected_bytes : 120000000ULL);
                            }
                            const float frac = (total_b > 0)
                                ? std::clamp(static_cast<float>(done_b) / static_cast<float>(total_b), 0.0f, 1.0f)
                                : 0.0f;
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.accent_hover,
                                    std::format("Setting up voice ({}): {:.1f} / {:.1f} MB",
                                                rec_name,
                                                static_cast<double>(done_b) / (1024.0 * 1024.0),
                                                static_cast<double>(total_b) / (1024.0 * 1024.0)));
                            }
                            ui.progress_bar(frac);
                            if (p.icon_btn(glyph::close, "Cancel Setup", button_variant::danger)) {
                                if (dl_rt_busy) { models_.cancel_download("sherpa-runtime"); }
                                if (dl_m_busy)  { models_.cancel_download(rec_tts_id); }
                                pending_auto_tts_activate_ = false;
                                pending_auto_tts_model_id_.clear();
                            }
                        } else if (!rt_ok || !model_ok) {
                            if (auto h = ui.hstack("##tts_auto_act", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                if (p.icon_btn(glyph::download, "Auto-Setup Voice", button_variant::primary)) {
                                    start_auto_tts_setup();
                                }
                                if (settings_.tts_provider != 0 && ui.button("Turn Off", button_variant::subtle)) {
                                    settings_.tts_provider = 0;
                                    commit_tts = true;
                                }
                            }
                            {
                                std::uint64_t need_bytes = (!rt_ok ? 8551938ULL : 0ULL) +
                                                           ((!model_ok && rec_entry) ? rec_entry->expected_bytes : 0ULL);
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.text_dim,
                                    std::format("Downloads ~{:.0f} MB ({}) for {}.",
                                                std::max(1.0, static_cast<double>(need_bytes) / (1024.0 * 1024.0)),
                                                rec_name, active_tts_lang.name));
                            }
                        } else {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    settings_.tts_provider == 0 ? pal.text_dim : pal.success,
                                    settings_.tts_provider == 0
                                        ? std::format("Ready to enable: {} ({})", rec_name, active_tts_lang.name)
                                        : std::format("Active: {} ({})", snap.tts_backend_label, active_tts_lang.name));
                            }
                            if (auto h = ui.hstack("##tts_auto_ready", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                if (settings_.tts_provider != 4) {
                                    if (p.icon_btn(glyph::speaker, "Enable Auto Voice", button_variant::primary)) {
                                        settings_.tts_provider = 4;
                                        settings_.tts_sherpa_model_id.clear();
                                        auto_sync_tts_cable_for_direction();
                                        commit_tts = true;
                                    }
                                } else if (ui.button("Turn Off", button_variant::subtle)) {
                                    settings_.tts_provider = 0;
                                    commit_tts = true;
                                }
                                if (settings_.tts_provider != 0 &&
                                    (settings_.tts_direction == 1 || settings_.tts_direction == 2)) {
                                    if (ui.button(settings_.tts_mic_passthrough ? "Resume TTS" : "Mic Passthrough",
                                                  settings_.tts_mic_passthrough ? button_variant::outline : button_variant::subtle)) {
                                        coord_.toggle_tts_passthrough();
                                    }
                                }
                            }
                        }

                        if (settings_.tts_provider != 0) {
                            if (settings_.tts_provider == 4) {
                                draw_sherpa_speaker_picker(false);
                            }
                            if (ui.toggle("Wait for peer silence before speaking", settings_.tts_wait_for_peer_silence)) {
                                commit_tts = true;
                            }
                            (void)ui.slider("TTS Volume", settings_.tts_volume, 0.10f, 1.0f);
                            commit_tts |= ui.item_deactivated_after_edit();
                            (void)ui.slider("TTS Speed", settings_.tts_speed, 0.70f, 1.50f);
                            commit_tts |= ui.item_deactivated_after_edit();

                            if (auto h = ui.hstack("##tts_btns_s", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                if (ui.button("Test Voice", button_variant::outline)) {
                                    const auto& sample_l = (settings_.tts_direction == 1) ? tgt_lang : my_lang;
                                    coord_.test_tts(std::string{sample_l.sample_phrase}, std::string{sample_l.code});
                                }
                                if (ui.button("Stop TTS", button_variant::subtle)) {
                                    coord_.stop_tts();
                                }
                            }
                            if (!snap.tts_error.empty()) {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(pal.warning, snap.tts_error);
                            }
                        }
                    } else {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(
                                pal.text_dim,
                                std::format("Voice Readback Engine (saved per pair {} <-> {})",
                                            my_lang.short_code, tgt_lang.short_code));
                        }
                        ui.set_next_item_width(std::min(500.0f, ui.content_width()));
                        if (ui.segmented("##tts_prov", {"Off", "Windows", "VOICEVOX", "OpenAI", "Sherpa"},
                                         settings_.tts_provider)) {
                            commit_tts = true;
                        }

                        if (settings_.tts_provider != 0) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.text_dim,
                                    "Speak Direction (Incoming = heard audio -> you · Outgoing = translated mic -> output)");
                            }
                            ui.set_next_item_width(std::min(360.0f, ui.content_width()));
                            if (ui.segmented("##tts_dir", {"Incoming", "Outgoing", "Both"}, settings_.tts_direction)) {
                                commit_tts = true;
                            }

                        if (settings_.tts_provider == 1) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Windows Voice");
                            }
                            if (auto r = ui.row({col_weight(1.0f), col_fixed(130.0f)}, tokens::space_sm, valign::center)) {
                                ui.set_next_item_width(-1.0f);
                                if (ui.combo("##tts_win_voice", tts_voice_idx_, item_list{tts_voice_labels_})) {
                                    if (tts_voice_idx_ <= 0 ||
                                        tts_voice_idx_ > static_cast<int>(tts_voices_.size())) {
                                        settings_.tts_voice.clear();
                                    } else {
                                        settings_.tts_voice = tts_voices_[static_cast<std::size_t>(tts_voice_idx_ - 1)].name;
                                    }
                                    settings_.save_current_pair_profile();
                                    commit_tts = true;
                                }
                                ui.row_next();
                                ui.set_next_item_align(halign::stretch);
                                if (ui.button("Refresh Voices", button_variant::outline)) {
                                    refresh_tts_devices();
                                }
                            }
                            if (tts_voice_idx_ == 0) {
                                std::string missing_langs;
                                const auto  check_lang = [&](const core::LanguageSpec& ls) {
                                    if (!audio::windows_tts_has_language(tts_voices_, ls.code)) {
                                        if (!missing_langs.empty()) { missing_langs += ", "; }
                                        missing_langs += std::format("{} ({})", ls.name, ls.short_code);
                                    }
                                };
                                if (settings_.tts_direction == 0 || settings_.tts_direction == 2) { check_lang(my_lang); }
                                if (settings_.tts_direction == 1 || settings_.tts_direction == 2) { check_lang(tgt_lang); }
                                if (!missing_langs.empty()) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.warning,
                                        std::format("No Windows voice installed for {}. Install its Speech pack in "
                                                    "Windows Settings -> Time & language -> Language, or use Kokoro / OpenAI.",
                                                    missing_langs));
                                }
                            }
                        } else if (settings_.tts_provider == 2) {
                            if (auto r = ui.row({col_weight(1.3f), col_weight(0.7f)}, tokens::space_md)) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("VOICEVOX Server URL");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_vv_url", settings_.tts_voicevox_url, "http://127.0.0.1:50021");
                                commit_tts |= ui.item_deactivated_after_edit();
                                ui.row_next();
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Speaker ID");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_vv_spk", settings_.tts_voice, "3");
                                commit_tts |= ui.item_deactivated_after_edit();
                            }
                            if (auto h = ui.hstack("##tts_vv_p", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Speakers:");
                                }
                                if (ui.button("Zundamon (3)", button_variant::subtle)) { settings_.tts_voice = "3"; commit_tts = true; }
                                if (ui.button("Metan (2)", button_variant::subtle)) { settings_.tts_voice = "2"; commit_tts = true; }
                                if (ui.button("Tsumugi (8)", button_variant::subtle)) { settings_.tts_voice = "8"; commit_tts = true; }
                            }
                        } else if (settings_.tts_provider == 3) {
                            if (auto r = ui.row({col_weight(1.2f), col_weight(0.8f), col_weight(0.8f)}, tokens::space_md)) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("OpenAI-Compatible TTS Base URL");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_oa_url", settings_.tts_openai_url, "http://127.0.0.1:8880/v1");
                                commit_tts |= ui.item_deactivated_after_edit();
                                ui.row_next();
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Model");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_oa_mod", settings_.tts_openai_model, "kokoro");
                                commit_tts |= ui.item_deactivated_after_edit();
                                ui.row_next();
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Voice");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_oa_v", settings_.tts_voice, "af_heart");
                                commit_tts |= ui.item_deactivated_after_edit();
                            }
                            if (auto h = ui.hstack("##tts_oa_p", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Kokoro Voices:");
                                }
                                if (ui.button("af_heart", button_variant::subtle)) { settings_.tts_voice = "af_heart"; commit_tts = true; }
                                if (ui.button("jf_alpha", button_variant::subtle)) { settings_.tts_voice = "jf_alpha"; commit_tts = true; }
                                if (ui.button("zf_xiaobei", button_variant::subtle)) { settings_.tts_voice = "zf_xiaobei"; commit_tts = true; }
                                if (ui.button("bf_emma", button_variant::subtle)) { settings_.tts_voice = "bf_emma"; commit_tts = true; }
                            }
                        } else if (settings_.tts_provider == 4) {
                            std::vector<std::string> tts_ids{""};
                            std::vector<std::string> tts_names{"Auto (Match Language)"};
                            int                      sel_mod = 0;
                            for (const auto& me : models_.catalog()) {
                                if (me.kind != core::ModelKind::tts_model || !models_.is_installed(me.id)) { continue; }
                                if (me.id == settings_.tts_sherpa_model_id) {
                                    sel_mod = static_cast<int>(tts_ids.size());
                                }
                                tts_ids.push_back(me.id);
                                tts_names.push_back(me.name);
                            }

                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Local Sherpa-ONNX Voice Model");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##tts_sh_mod", sel_mod, item_list{tts_names})) {
                                settings_.tts_sherpa_model_id =
                                    (sel_mod > 0 && sel_mod < static_cast<int>(tts_ids.size()))
                                        ? tts_ids[static_cast<std::size_t>(sel_mod)]
                                        : std::string{};
                                settings_.tts_voice.clear();
                                commit_tts = true;
                            }

                            if (!models_.sherpa_runtime_has_tts() || tts_ids.size() <= 1) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.warning,
                                        !models_.sherpa_runtime_has_tts()
                                            ? "Full Sherpa-ONNX Audio Runtime (without -no-tts) is required. Upgrade in Models or use Auto-Setup."
                                            : "No local Sherpa TTS model downloaded yet. Install one in Models -> Section 4.");
                                }
                                if (p.icon_btn(glyph::models, "Open Models Tab", button_variant::outline)) {
                                    tab_ = NavTab::models;
                                }
                            } else {
                                draw_sherpa_speaker_picker(true);

                                const auto fam = audio::classify_sherpa_tts_id(resolved_tts_id);
                                (void)ui.slider("Sherpa TTS CPU Threads", settings_.tts_sherpa_threads, 1, 8);
                                commit_tts |= ui.item_deactivated_after_edit();
                                if (fam == audio::SherpaTtsFamily::supertonic || fam == audio::SherpaTtsFamily::zipvoice ||
                                    fam == audio::SherpaTtsFamily::unknown) {
                                    (void)ui.slider("Supertonic / Flow Denoise Steps", settings_.tts_sherpa_steps, 2, 16);
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                                (void)ui.slider("Sentence Silence Scale", settings_.tts_sherpa_silence_scale, 0.05f, 0.60f);
                                commit_tts |= ui.item_deactivated_after_edit();

                                if (fam == audio::SherpaTtsFamily::pocket || fam == audio::SherpaTtsFamily::zipvoice) {
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Reference Audio WAV Path (optional 3-10s clean voice sample)");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_ref_wav", settings_.tts_ref_audio_path, "C:\\path\\to\\voice_sample.wav");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Reference Audio Transcript (needed for ZipVoice)");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_ref_txt", settings_.tts_ref_text, "Exact words spoken inside WAV");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                            }
                        }

                        if ((settings_.tts_provider == 2 || settings_.tts_provider == 3) &&
                            ui.collapsing_header("Managed Local GPU Sidecar (Optional · Auto-Launch & VRAM Unload)")) {
                            if (ui.toggle("Auto-launch & manage external TTS server", settings_.tts_sidecar_enabled)) {
                                commit_tts = true;
                            }
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Sidecar Executable / Python Path");
                            }
                            ui.set_next_item_width(-1.0f);
                            (void)ui.input_text("##tts_sc_exe", settings_.tts_sidecar_exe, "C:\\path\\to\\python.exe or engine.exe");
                            commit_tts |= ui.item_deactivated_after_edit();
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Command Arguments");
                            }
                            ui.set_next_item_width(-1.0f);
                            (void)ui.input_text("##tts_sc_arg", settings_.tts_sidecar_args, "-m uvicorn api:app --port 8880");
                            commit_tts |= ui.item_deactivated_after_edit();
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Health Check URL (empty = auto)");
                            }
                            ui.set_next_item_width(-1.0f);
                            (void)ui.input_text("##tts_sc_hlth", settings_.tts_sidecar_health_url, "http://127.0.0.1:8880/health");
                            commit_tts |= ui.item_deactivated_after_edit();
                            (void)ui.slider("Auto-Unload Idle Sidecar (min · 0 = Never)", settings_.tts_sidecar_idle_unload_min, 0, 30);
                            commit_tts |= ui.item_deactivated_after_edit();

                            if (auto h = ui.hstack("##tts_sc_bar", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_colored(snap.tts_sidecar_running ? pal.success : pal.text_dim,
                                                    snap.tts_sidecar_running ? "Sidecar Status: Running" : "Sidecar Status: Standby");
                                }
                                if (snap.tts_sidecar_running && ui.button("Stop Sidecar", button_variant::subtle)) {
                                    coord_.stop_tts_sidecar();
                                }
                            }
                        }

                        draw_output_device_picker(true);

                        if (ui.toggle("Wait for peer silence before speaking", settings_.tts_wait_for_peer_silence)) {
                            commit_tts = true;
                        }
                        if (settings_.tts_direction == 1 || settings_.tts_direction == 2) {
                            if (ui.toggle("Mic Passthrough (pause outgoing TTS temporarily)", settings_.tts_mic_passthrough)) {
                                commit_tts = true;
                            }
                            if (ui.toggle("Enable global hotkey to toggle Mic Passthrough", settings_.tts_passthrough_hotkey_enabled)) {
                                commit_tts = true;
                            }
                            if (settings_.tts_passthrough_hotkey_enabled) {
                                ui.set_next_item_width(std::min(380.0f, ui.content_width()));
                                if (ui.hotkey_chord("Passthrough Toggle Key", settings_.tts_passthrough_chord)) {
                                    commit_tts = true;
                                }
                            }
                        }

                        (void)ui.slider("TTS Volume", settings_.tts_volume, 0.10f, 1.0f);
                        commit_tts |= ui.item_deactivated_after_edit();
                        (void)ui.slider("TTS Speed", settings_.tts_speed, 0.70f, 1.50f);
                        commit_tts |= ui.item_deactivated_after_edit();

                        if (auto h = ui.hstack("##tts_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (ui.button("Test Voice", button_variant::outline)) {
                                const auto& sample_l = (settings_.tts_direction == 1) ? tgt_lang : my_lang;
                                coord_.test_tts(std::string{sample_l.sample_phrase}, std::string{sample_l.code});
                            }
                            if (ui.button("Stop TTS", button_variant::subtle)) {
                                coord_.stop_tts();
                            }
                        }
                        if (!snap.tts_error.empty()) {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(pal.warning, snap.tts_error);
                        }
                    }
                    }

                    if (commit_tts) {
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                        coord_.sync_language_and_tts();
                    }
                }

                if (auto c = p.card("Desktop Mini-HUD & Window", glyph::hud)) {
                    if (ui.toggle("Show Always-on-Top Mini-HUD (Ctrl+H)", settings_.show_hud)) {
                        hud_.set_visible(settings_.show_hud);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Mini-HUD Click-Through (Ctrl+Shift+H · mouse passes through)", settings_.hud_click_through)) {
                        hud_.set_click_through(settings_.hud_click_through);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Mini-HUD Auto-scroll to bottom", settings_.hud_auto_scroll)) {
                        hud_.set_auto_scroll(settings_.hud_auto_scroll);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    {
                        int f_idx = std::clamp(settings_.hud_font_delta + 1, 0, 2);
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_dim("Mini-HUD Caption Text Size");
                        }
                        ui.set_next_item_width(std::min(280.0f, ui.content_width()));
                        if (ui.segmented("##hud_fsz", {"Compact", "Normal", "Large"}, f_idx)) {
                            settings_.hud_font_delta = f_idx - 1;
                            hud_.set_font_delta(settings_.hud_font_delta);
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }
                    if (ui.slider("Mini-HUD Opacity", settings_.hud_opacity, 0.30f, 1.0f)) {
                        hud_.set_opacity(settings_.hud_opacity);
                    }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    ui.separator();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Live Quick Language Presets (shown on Live top bar)");
                    }
                    {
                        auto presets = core::parse_language_presets(settings_.language_presets);
                        bool changed = false;
                        int  del_idx = -1;
                        ui.begin_flex({.gap_x = tokens::space_sm, .gap_y = tokens::space_sm});
                        for (std::size_t i = 0; i < presets.size(); ++i) {
                            const auto& a = core::find_language(presets[i].my_lang);
                            const auto& b = core::find_language(presets[i].target_lang);
                            chip_options opts;
                            opts.closable = presets.size() > 1;
                            ui.push_id(static_cast<int>(i) + 900);
                            if (ui.chip(std::format("{} ↔ {}", a.short_code, b.short_code), opts).closed) {
                                del_idx = static_cast<int>(i);
                            }
                            ui.pop_id();
                        }
                        ui.end_flex();
                        if (del_idx >= 0) {
                            presets.erase(presets.begin() + del_idx);
                            changed = true;
                        }
                        if (auto h = ui.hstack("##lp_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (p.icon_btn(glyph::pin, std::format("Pin {} ↔ {}", my_lang.short_code, tgt_lang.short_code),
                                           button_variant::outline)) {
                                bool exists = false;
                                for (const auto& pr : presets) {
                                    if (pr.my_lang == my_lang.code && pr.target_lang == tgt_lang.code) {
                                        exists = true;
                                        break;
                                    }
                                }
                                if (!exists && presets.size() < 6) {
                                    presets.push_back({std::string{my_lang.code}, std::string{tgt_lang.code}});
                                    changed = true;
                                }
                            }
                            if (ui.button("Reset Presets", button_variant::subtle)) {
                                settings_.language_presets = "ru:ja,ru:en,en:ja";
                                (void)settings_.save(core::paths::settings_file());
                            }
                        }
                        if (changed) {
                            settings_.language_presets = core::serialize_language_presets(presets);
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }

                    (void)ui.slider("UI Scale (%)", settings_.ui_scale_pct, 80, 150);
                    if (ui.item_deactivated_after_edit()) {
                        scale_req_ = settings_.ui_scale_pct;
                        (void)settings_.save(core::paths::settings_file());
                    }

                    if (auto h = ui.hstack("##hud_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                        if (ui.button("Export Session (Markdown)", button_variant::outline)) {
                            (void)ui.copy_text(coord_.export_markdown());
                            ui.toast("Exported", "Markdown transcript copied to clipboard", toast_kind::success, 2.5f);
                        }
                        if (ui.button("Open Config Folder", button_variant::standard)) {
                            const std::wstring dir = core::text::widen(core::paths::config_dir());
                            ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        }
                    }
                }
            } else {
                // Sub-tab 3: Compact Multi-Language Glossary & Hallucination Filter
                if (auto c = p.card("Custom Glossary (Multi-Language & S2T Fixes)", glyph::glossary)) {
                    const std::string mode_labels[] = {
                        std::format("{} ↔ {}", my_lang.short_code, tgt_lang.short_code),
                        std::format("{} → {}", my_lang.short_code, tgt_lang.short_code),
                        std::format("{} → {}", tgt_lang.short_code, my_lang.short_code),
                        std::format("{} · S2T", my_lang.short_code),
                        std::format("{} · S2T", tgt_lang.short_code),
                        "Any → Any",
                    };
                    const item_list mode_items{mode_labels};
                    new_glossary_mode_ = std::clamp(new_glossary_mode_, 0, 5);
                    const bool is_s2t_mode = (new_glossary_mode_ == 3 || new_glossary_mode_ == 4);

                    if (auto r = ui.row({col_fixed(108.0f), col_weight(1.0f), col_weight(1.0f), col_fixed(92.0f)},
                                        tokens::space_sm)) {
                        ui.set_next_item_width(-1.0f);
                        (void)ui.combo("##g_mode", new_glossary_mode_, mode_items);
                        ui.row_next();
                        ui.set_next_item_width(-1.0f);
                        (void)ui.input_text("##g_src", new_source_,
                                            is_s2t_mode ? "Heard typos (a, b)..." : "Source term...");
                        ui.row_next();
                        ui.set_next_item_width(-1.0f);
                        (void)ui.input_text("##g_dst", new_target_,
                                            is_s2t_mode ? "Fixed word..." : "Preferred output...");
                        ui.row_next();
                        ui.set_next_item_align(halign::stretch);
                        const std::string_view src_trim = core::text::trim(new_source_);
                        const std::string_view dst_trim = core::text::trim(new_target_);
                        const bool             is_edit  = (editing_glossary_idx_ >= 0);
                        if (ui.button(is_edit ? "Save" : "Add", button_variant::primary) &&
                            !src_trim.empty() && !dst_trim.empty()) {
                            core::GlossaryEntry entry;
                            entry.source  = std::string{src_trim};
                            entry.target  = std::string{dst_trim};
                            entry.enabled = true;
                            switch (new_glossary_mode_) {
                            case 0:
                                entry.src_lang = my_lang.code;
                                entry.dst_lang = tgt_lang.code;
                                entry.bidi     = true;
                                break;
                            case 1:
                                entry.src_lang = my_lang.code;
                                entry.dst_lang = tgt_lang.code;
                                break;
                            case 2:
                                entry.src_lang = tgt_lang.code;
                                entry.dst_lang = my_lang.code;
                                break;
                            case 3:
                                entry.src_lang    = my_lang.code;
                                entry.asr_replace = true;
                                break;
                            case 4:
                                entry.src_lang    = tgt_lang.code;
                                entry.asr_replace = true;
                                break;
                            case 5:
                            default:
                                break;
                            }
                            {
                                auto lk = glossary_.lock();
                                if (is_edit && editing_glossary_idx_ < static_cast<int>(glossary_.entries.size())) {
                                    entry.enabled = glossary_.entries[static_cast<std::size_t>(editing_glossary_idx_)].enabled;
                                    glossary_.entries[static_cast<std::size_t>(editing_glossary_idx_)] = std::move(entry);
                                } else {
                                    glossary_.entries.push_back(std::move(entry));
                                }
                            }
                            (void)glossary_.save(core::paths::glossary_file());
                            editing_glossary_idx_ = -1;
                            new_source_.clear();
                            new_target_.clear();
                        }
                    }

                    if (auto r = ui.row({col_weight(1.0f), col_fixed(172.0f)}, tokens::space_sm)) {
                        ui.set_next_item_width(-1.0f);
                        (void)ui.search_input("##g_filter", glossary_filter_, "Filter rules...");
                        ui.row_next();
                        ui.set_next_item_width(-1.0f);
                        (void)ui.segmented("##g_scope",
                                           {std::format("{} ↔ {}", my_lang.short_code, tgt_lang.short_code), "All"},
                                           glossary_scope_filter_);
                    }

                    const std::string q             = core::fold_utf8_case_same_len(core::text::trim(glossary_filter_));
                    bool              save_glossary = false;
                    int               remove_idx    = -1;
                    int               edit_req_idx  = -1;
                    std::size_t       shown_count   = 0;
                    std::size_t       total_count   = 0;
                    std::vector<std::size_t> visible;

                    {
                        auto lk     = glossary_.lock();
                        total_count = glossary_.entries.size();
                        visible.reserve(total_count);
                        for (std::size_t i = 0; i < total_count; ++i) {
                            const auto& e = glossary_.entries[i];
                            if (glossary_scope_filter_ == 0 && !e.matches_pair_filter(my_lang.code, tgt_lang.code)) {
                                continue;
                            }
                            if (!q.empty()) {
                                const std::string f_src = core::fold_utf8_case_same_len(e.source);
                                const std::string f_dst = core::fold_utf8_case_same_len(e.target);
                                if (f_src.find(q) == std::string::npos && f_dst.find(q) == std::string::npos) {
                                    continue;
                                }
                            }
                            visible.push_back(i);
                        }
                        shown_count = visible.size();

                        if (!visible.empty()) {
                            ui.begin_flex({.gap_x = tokens::space_sm, .gap_y = tokens::space_sm});
                            for (const std::size_t idx : visible) {
                                auto& e = glossary_.entries[idx];

                                std::string scope_tag;
                                if (e.asr_replace) {
                                    const std::string_view sl = e.src_lang.empty()
                                        ? "*"
                                        : core::find_language(e.src_lang).short_code;
                                    scope_tag = std::format("{}·S2T", sl);
                                } else if (e.src_lang.empty() && e.dst_lang.empty()) {
                                    scope_tag = "ALL";
                                } else {
                                    const std::string_view sl = e.src_lang.empty()
                                        ? "*"
                                        : core::find_language(e.src_lang).short_code;
                                    const std::string_view dl = e.dst_lang.empty()
                                        ? "*"
                                        : core::find_language(e.dst_lang).short_code;
                                    scope_tag = std::format("{}{}{}", sl, e.bidi ? "↔" : "→", dl);
                                }

                                const std::string_view psrc = e.primary_source();
                                int extra_aliases = 0;
                                for (char ch : e.source) {
                                    if (ch == ',' || ch == ';') { ++extra_aliases; }
                                }
                                const std::string src_disp = (extra_aliases > 0)
                                    ? std::format("{} (+{})", psrc, extra_aliases)
                                    : std::string{psrc};

                                std::string pill_txt = std::format("[{}] {} {} {}",
                                                                   scope_tag, src_disp, e.bidi ? "↔" : "→", e.target);
                                if (core::text::utf8_char_count(pill_txt) > 36) {
                                    pill_txt = core::text::utf8_truncate_chars(pill_txt, 35) + "…";
                                }

                                chip_options opts;
                                opts.closable = true;
                                opts.selected = &e.enabled;
                                opts.tint     = (static_cast<int>(idx) == editing_glossary_idx_)
                                    ? pal.warning
                                    : (e.asr_replace ? pal.peer_accent : pal.accent);

                                ui.push_id(static_cast<int>(idx));
                                const chip_result cr = ui.chip(pill_txt, opts);
                                if (ui.item_clicked(mouse_button::right)) {
                                    edit_req_idx = static_cast<int>(idx);
                                }
                                if (ui.item_hovered()) {
                                    ui.tooltip(std::format("{}: {} {} {}\nClick: {} · Right-click: edit · ×: remove",
                                                           e.asr_replace ? "S2T Fix" : "Glossary",
                                                           e.source, e.bidi ? "↔" : "→", e.target,
                                                           e.enabled ? "disable" : "enable"));
                                }
                                ui.pop_id();

                                if (cr.clicked) { save_glossary = true; }
                                if (cr.closed) { remove_idx = static_cast<int>(idx); }
                            }
                            ui.end_flex();
                        }

                        if (edit_req_idx >= 0 && edit_req_idx < static_cast<int>(glossary_.entries.size())) {
                            if (edit_req_idx == editing_glossary_idx_) {
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                            } else {
                                const auto& ed        = glossary_.entries[static_cast<std::size_t>(edit_req_idx)];
                                editing_glossary_idx_ = edit_req_idx;
                                new_source_           = ed.source;
                                new_target_           = ed.target;
                                if (ed.asr_replace) {
                                    new_glossary_mode_ = (ed.src_lang == tgt_lang.code) ? 4 : 3;
                                } else if (ed.src_lang.empty() && ed.dst_lang.empty()) {
                                    new_glossary_mode_ = 5;
                                } else if (ed.bidi && ((ed.src_lang == my_lang.code && ed.dst_lang == tgt_lang.code) ||
                                                       (ed.src_lang == tgt_lang.code && ed.dst_lang == my_lang.code))) {
                                    new_glossary_mode_ = 0;
                                } else if (ed.src_lang == tgt_lang.code && ed.dst_lang == my_lang.code) {
                                    new_glossary_mode_ = 2;
                                } else {
                                    new_glossary_mode_ = 1;
                                }
                            }
                        }

                        if (remove_idx >= 0) {
                            glossary_.entries.erase(glossary_.entries.begin() + remove_idx);
                            if (editing_glossary_idx_ == remove_idx) {
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                            } else if (editing_glossary_idx_ > remove_idx) {
                                --editing_glossary_idx_;
                            }
                            save_glossary = true;
                        }
                    }

                    if (save_glossary) {
                        (void)glossary_.save(core::paths::glossary_file());
                    }

                    if (auto fh = ui.hstack("##g_footer",
                                            {.gap = tokens::space_sm, .mode = justify::space_between, .align_y = valign::center})) {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            if (total_count == 0) {
                                ui.text_dim("No glossary rules yet.");
                            } else if (shown_count == 0) {
                                ui.text_dim("No rules match the current filter.");
                            } else {
                                ui.text_dim(std::format("{}/{} rules · Click: toggle · Right-click: edit",
                                                        shown_count, total_count));
                            }
                        }
                        if (auto bh = ui.hstack("##g_fbtns", {.gap = tokens::space_sm, .align_y = valign::center})) {
                            if (editing_glossary_idx_ >= 0 && ui.button("Cancel", button_variant::subtle)) {
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                            }
                            if (ui.button("Reset Defaults", button_variant::subtle)) {
                                {
                                    auto lk = glossary_.lock();
                                    glossary_.entries = core::Glossary::defaults().entries;
                                }
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                                (void)glossary_.save(core::paths::glossary_file());
                                ui.toast("Glossary Reset", "Restored curated VRChat & S2T defaults", toast_kind::info, 2.5f);
                            }
                        }
                    }
                }

                if (auto c = p.card("Hallucination Filter Blocklist", glyph::shield)) {
                    bool save_blk = false;
                    if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f)}, tokens::space_sm)) {
                        ui.set_next_item_width(-1.0f);
                        (void)ui.input_text("##blk_add", new_block_phrase_, "Phantom phrase to drop...");
                        ui.row_next();
                        ui.set_next_item_align(halign::stretch);
                        if (ui.button("Block", button_variant::outline) && !core::text::trim(new_block_phrase_).empty()) {
                            {
                                auto lk = glossary_.lock();
                                glossary_.blocked_hallucinations.push_back(new_block_phrase_);
                            }
                            save_blk = true;
                            new_block_phrase_.clear();
                        }
                    }
                    {
                        auto lk = glossary_.lock();
                        if (glossary_.blocked_hallucinations.empty()) {
                            ui.text_dim("No blocked phrases configured.");
                        } else {
                            int del_blk = -1;
                            chip_options blk_opts;
                            blk_opts.closable = true;
                            ui.begin_flex({.gap_x = tokens::space_sm, .gap_y = tokens::space_sm});
                            for (std::size_t i = 0; i < glossary_.blocked_hallucinations.size(); ++i) {
                                ui.push_id(static_cast<int>(i));
                                if (ui.chip(glossary_.blocked_hallucinations[i], blk_opts).closed) {
                                    del_blk = static_cast<int>(i);
                                }
                                ui.pop_id();
                            }
                            ui.end_flex();
                            if (del_blk >= 0) {
                                glossary_.blocked_hallucinations.erase(glossary_.blocked_hallucinations.begin() + del_blk);
                                save_blk = true;
                            }
                        }
                    }
                    if (save_blk) {
                        (void)glossary_.save(core::paths::glossary_file());
                    }
                }
            }
        });
    }
}

} // namespace vrctt::ui
