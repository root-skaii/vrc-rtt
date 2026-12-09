#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>

namespace vrctt::ui {

using namespace strata;

void Shell::draw_diagnostics_view(Painter& p, const pipeline::PipelineSnapshot& snap)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();

    // Top subtab switch: Telemetry & Logs | Local Audio Flight Recorder
    {
        ui.set_next_item_width(std::min(300.0f, ui.content_width()));
        (void)ui.segmented("##diag_subtabs", {"Telemetry & Logs", "Audio Recorder"}, diag_subtab_);
    }

    if (diag_subtab_ == 1) {
        const auto& rec = snap.recorder;
        bool        changed = false;

        // Privacy & Local-Only Summary Strip
        if (auto c = p.card("Local-Only Audio Flight Recorder", glyph::shield)) {
            ui.text_wrapped_colored(
                pal.text_dim,
                "Captures raw pre-DSP audio strictly on your PC for offline VAD, denoiser, ASR, and translation benchmarking. "
                "Never sent over the network, excluded from debug bundles, and muted mic audio is always zeroed.");
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.push_color(style_color::text, pal.text_faint);
                ui.text_ellipsis(std::format("Folder: {} · {:.1f} MB used ({} incident clips, {} sessions)",
                                             core::paths::recordings_dir(),
                                             rec.disk_used_mb,
                                             rec.incidents_count,
                                             rec.sessions_count));
                ui.pop_color();
            }
            if (!rec.last_error.empty()) {
                ui.text_wrapped_colored(pal.warning, std::format("Last error: {}", rec.last_error));
            }
        }

        // Dual-Mode Controls: Mode A (ShadowPlay Ring Buffer) | Mode B (Continuous Session Capture)
        if (auto row = ui.row({col_weight(1.1f), col_weight(1.0f)}, tokens::space_md)) {
            if (auto c = p.card("Mode A · Rolling Incident Ring Buffer", glyph::lightning)) {
                if (ui.toggle("Enable Rolling Ring Buffer (VRChat Peer 48 kHz Stereo Float32)",
                              settings_.recorder_ring_enabled)) {
                    changed = true;
                }
                if (ui.toggle("Also capture my Microphone (respects VRChat Mute & PTT)",
                              settings_.recorder_include_mic)) {
                    changed = true;
                }

                ui.set_next_item_width(std::min(320.0f, ui.content_width()));
                if (ui.slider("Ring Window (sec)", settings_.recorder_ring_seconds, 15, 90)) {
                    changed = true;
                }

                if (ui.toggle("Enable Global Save-Clip Hotkey (works inside VRChat)",
                              settings_.recorder_clip_hotkey_enabled)) {
                    changed = true;
                }
                if (settings_.recorder_clip_hotkey_enabled) {
                    ui.set_next_item_width(std::min(320.0f, ui.content_width()));
                    if (ui.hotkey_chord("Save Incident Clip Key", settings_.recorder_clip_chord)) {
                        changed = true;
                    }
                }

                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.push_color(style_color::text, pal.text_dim);
                    if (rec.ring_enabled && rec.peer_sample_rate > 0) {
                        std::string buf_info = std::format("Peer buffer: {:.1f}s / {}s ({} Hz {}ch f32)",
                                                           rec.peer_ring_sec, settings_.recorder_ring_seconds,
                                                           rec.peer_sample_rate, rec.peer_channels);
                        if (rec.include_mic && rec.mic_sample_rate > 0) {
                            buf_info += std::format(" · Mic: {:.1f}s ({} Hz {}ch)",
                                                    rec.mic_ring_sec, rec.mic_sample_rate, rec.mic_channels);
                        }
                        ui.text_ellipsis(buf_info);
                    } else if (rec.ring_enabled) {
                        ui.text_ellipsis("Ring buffer armed  waiting for VRChat audio packets...");
                    } else {
                        ui.text_ellipsis("Ring buffer off (0 MB RAM, 0% CPU overhead)");
                    }
                    ui.pop_color();
                }

                if (auto h = ui.hstack("##rec_clip_actions", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                    if (p.icon_btn(glyph::download,
                                   std::format("Save Last {}s Clip", settings_.recorder_ring_seconds),
                                   button_variant::primary)) {
                        if (!settings_.recorder_ring_enabled) {
                            ui.toast("Ring Buffer Off",
                                     "Turn on the Rolling Ring Buffer first to capture incident clips",
                                     toast_kind::warning, 3.0f);
                        } else if (coord_.save_recorder_incident_clip({})) {
                            ui.toast("Saved Incident Clip",
                                     "Raw float32 WAV + VAD/ASR snapshot written locally",
                                     toast_kind::success, 3.0f);
                        } else {
                            ui.toast("No Audio Buffered Yet",
                                     "Wait a moment for VRChat audio before clipping",
                                     toast_kind::warning, 3.0f);
                        }
                    }
                }

                // Quick 1-click scenario tagging for the most recently saved incident clip
                if (!rec.last_clip_dir.empty()) {
                    const std::string clip_name = core::text::narrow(
                        std::filesystem::path{core::text::widen(rec.last_clip_dir)}.filename().wstring());
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.push_color(style_color::text, pal.text_dim);
                        ui.text_ellipsis(std::format("Tag latest clip ({}):", clip_name));
                        ui.pop_color();
                    }
                    static constexpr std::array<std::pair<const char*, const char*>, 7> k_tags{{
                        {"Quiet", "quiet"},
                        {"Music Only", "music_only"},
                        {"Speech+Music", "speech_over_music"},
                        {"Noisy", "noisy"},
                        {"Cutoff", "cutoff"},
                        {"Hallucination", "hallucination"},
                        {"Bad MT", "mistranslation"},
                    }};
                    if (auto th = ui.hstack("##rec_quick_tags", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                        for (const auto& [label, key] : k_tags) {
                            const bool selected = (rec.last_clip_tag == key);
                            if (ui.button(label, selected ? button_variant::primary : button_variant::subtle)) {
                                if (coord_.tag_last_recorder_incident(key)) {
                                    ui.toast("Clip Tagged", std::format("Tagged latest clip as '{}'", key),
                                             toast_kind::info, 2.0f);
                                }
                            }
                        }
                    }
                }
            }

            ui.row_next();

            if (auto c = p.card("Mode B · Continuous Session Capture", glyph::mic)) {
                {
                    auto tf = ui.with_font(fonts_.bold);
                    if (rec.session_active) {
                        const int sec = static_cast<int>(rec.session_elapsed_sec);
                        ui.push_color(style_color::text, pal.danger);
                        ui.textf("RECORDING SESSION · {:02d}:{:02d}", sec / 60, sec % 60);
                        ui.pop_color();
                    } else {
                        ui.push_color(style_color::text, pal.text_dim);
                        ui.text("Standby (not recording)");
                        ui.pop_color();
                    }
                }

                ui.text_wrapped_colored(
                    pal.text_dim,
                    "Records chunked 10-minute PCM16 WAVs + synced events.jsonl for full-session false-trigger & VAD stress tests.");

                ui.set_next_item_width(std::min(260.0f, ui.content_width()));
                if (ui.segmented("##rec_ses_qual", {"16 kHz Mono", "48 kHz Stereo"},
                                 settings_.recorder_session_quality)) {
                    changed = true;
                }
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_wrapped_colored(
                        pal.text_dim,
                        settings_.recorder_session_quality == 0
                            ? "Compact PCM16 (~1.9 MB/min)  best for long VAD/ASR/music false-trigger runs."
                            : "Full-band Stereo PCM16 (~11.5 MB/min)  for 48 kHz DPDFNet, UVR, & spatial BGM research.");
                }

                ui.set_next_item_width(std::min(260.0f, ui.content_width()));
                if (ui.slider("Session Disk Cap (MB)", settings_.recorder_max_disk_mb, 256, 16384)) {
                    changed = true;
                }
                {
                    auto cf = ui.with_font(fonts_.caption);
                    ui.text_wrapped_colored(pal.text_faint,
                                            "Auto-prunes oldest continuous sessions above cap; never deletes manually clipped incidents.");
                }

                if (auto h = ui.hstack("##rec_ses_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                    if (!rec.session_active) {
                        if (p.icon_btn(glyph::play, "Start Session Recording", button_variant::primary)) {
                            if (coord_.start_recorder_session()) {
                                ui.toast("Session Recording Started",
                                         "Streaming chunked WAV + events.jsonl locally",
                                         toast_kind::info, 3.0f);
                            }
                        }
                    } else {
                        if (p.icon_btn(glyph::pause, "Stop Session Recording", button_variant::danger)) {
                            coord_.stop_recorder_session();
                            ui.toast("Session Recording Stopped",
                                     "WAV headers finalized cleanly on disk",
                                     toast_kind::success, 3.0f);
                        }
                    }
                }

                if (auto h = ui.hstack("##rec_storage_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                    if (p.icon_btn(glyph::doc, "Open Recordings Folder", button_variant::standard)) {
                        const std::string dir = core::paths::recordings_dir();
                        (void)core::paths::ensure_dir(dir);
                        const std::wstring wdir = core::text::widen(dir);
                        ::ShellExecuteW(nullptr, L"open", wdir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    if (p.icon_btn(glyph::trash, "Delete All Recordings", button_variant::danger)) {
                        pending_delete_recordings_ = true;
                    }
                }
            }
        }

        if (changed) {
            coord_.apply_recorder_settings();
            (void)settings_.save(core::paths::settings_file());
        }
        return;
    }

    // 1. Live Pipeline Telemetry Row (scoped title font + clean caption subtitles)
    if (auto row = ui.row({col_weight(1.0f), col_weight(1.0f), col_weight(1.0f), col_weight(1.0f)}, tokens::space_md)) {
        if (auto c = p.card("Speech Recognition", glyph::mic)) {
            {
                auto tf = ui.with_font(fonts_.title);
                ui.textf("{:.0f} ms", snap.telemetry.last_asr_ms);
            }
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.push_color(style_color::text, pal.text_dim);
                if (snap.live_mem.has_vram) {
                    ui.text_ellipsis(std::format("{} · RAM {}MB · VRAM {}/{}MB",
                                                 snap.asr_backend_label,
                                                 snap.live_mem.app_ram_mb,
                                                 snap.live_mem.vram_used_mb,
                                                 snap.live_mem.vram_budget_mb));
                } else if (snap.live_mem.app_ram_mb > 0) {
                    ui.text_ellipsis(std::format("{} · RAM {}MB", snap.asr_backend_label, snap.live_mem.app_ram_mb));
                } else {
                    ui.text_ellipsis(snap.asr_backend_label);
                }
                ui.pop_color();
            }
        }
        ui.row_next();
        if (auto c = p.card("Translation Latency", glyph::translate)) {
            {
                auto tf = ui.with_font(fonts_.title);
                if (snap.telemetry.last_ttft_ms > 0.0 && snap.telemetry.last_llm_ms > 0.0) {
                    ui.textf("{:.0f} ms (TTFT {:.0f})", snap.telemetry.last_llm_ms, snap.telemetry.last_ttft_ms);
                } else {
                    ui.textf("{:.0f} ms", snap.telemetry.last_llm_ms);
                }
            }
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.push_color(style_color::text, pal.text_dim);
                ui.text_ellipsis(std::format("OK: {} · Cache: {} · Err: {}",
                                             snap.telemetry.translations_ok,
                                             snap.telemetry.cache_hits,
                                             snap.telemetry.translations_failed));
                ui.pop_color();
            }
        }
        ui.row_next();
        if (auto c = p.card("Voice Activity Gate", glyph::sliders)) {
            {
                auto tf = ui.with_font(fonts_.title);
                ui.textf("{} / {}", snap.telemetry.mic_utterances, snap.telemetry.peer_utterances);
            }
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.push_color(style_color::text, pal.text_dim);
                ui.text_ellipsis(std::format("Filtered noise: {}", snap.telemetry.hallucinations_dropped));
                ui.pop_color();
            }
        }
        ui.row_next();
        if (auto c = p.card("VRChat OSC", glyph::link)) {
            {
                auto tf = ui.with_font(fonts_.title);
                ui.text(settings_.osc_enabled ? (snap.osc_recv_bound ? "Connected" : "Send Ready") : "Disabled");
            }
            {
                auto cf = ui.with_font(fonts_.caption);
                ui.push_color(style_color::text, pal.text_dim);
                ui.text_ellipsis(settings_.osc_query_enabled && !snap.osc_query_summary.empty()
                                     ? std::format("{}:{} / in :{} · {}", settings_.osc_host,
                                                   snap.osc_active_send_port, snap.osc_active_recv_port,
                                                   snap.osc_query_summary)
                                     : std::format("{}:{} / in :{}", settings_.osc_host,
                                                   snap.osc_active_send_port, snap.osc_active_recv_port));
                ui.pop_color();
            }
        }
    }

    // 2. Latency Chart + Test Bench
    if (auto row = ui.row({col_weight(1.3f), col_weight(1.0f)}, tokens::space_md)) {
        if (auto c = p.card("Pipeline Latency History (ms)", glyph::diagnostics)) {
            if (snap.telemetry.total_history.empty()) {
                ui.text_wrapped_colored(pal.text_dim,
                                        "Speak or run a test phrase on the right to populate real-time latency telemetry.");
            } else {
                const std::array<plot_series, 3> series{
                    plot_series{"ASR", snap.telemetry.asr_history, pal.accent},
                    plot_series{"LLM", snap.telemetry.llm_history, pal.peer_accent},
                    plot_series{"Total", snap.telemetry.total_history, pal.warning},
                };
                plot_options po{};
                po.size               = {0.0f, 120.0f};
                po.y.unit             = "ms";
                po.fill               = true;
                po.interactive_legend = true;
                ui.plot("##lat_plot", series, po);
            }
        }
        ui.row_next();
        if (auto c = p.card("Interactive Test Bench", glyph::play)) {
            const auto& my_lang  = core::find_language(settings_.my_language);
            const auto& tgt_lang = core::find_language(settings_.target_language);
            if (auto h = ui.hstack("##diag_tests", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                if (p.icon_btn(glyph::play, std::format("Test {} -> {}", my_lang.short_code, tgt_lang.short_code),
                               button_variant::primary)) {
                    coord_.run_synthetic_test(core::UtteranceDirection::outgoing, std::string{my_lang.sample_phrase});
                }
                if (p.icon_btn(glyph::play, std::format("Test {} -> {}", tgt_lang.short_code, my_lang.short_code),
                               button_variant::outline)) {
                    coord_.run_synthetic_test(core::UtteranceDirection::incoming, std::string{tgt_lang.sample_phrase});
                }
            }

            if (auto h = ui.hstack("##diag_tools", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                if (p.icon_btn(glyph::send, "Send OSC Ping", button_variant::standard)) {
                    coord_.send_osc_ping();
                    ui.toast("OSC Sent", "Check your VRChat chatbox above your avatar", toast_kind::info, 2.5f);
                }
                if (p.icon_btn(glyph::copy, "Copy Debug Bundle", button_variant::standard)) {
                    const auto sys = coord_.sysinfo();
                    const std::string bundle = std::format(
                        "=== VRC-RTT Debug Bundle ===\n"
                        "OS: {} (Build {})\nGPU: {} ({} MB, Vulkan={})\nCPU: {} threads (AVX2={})\n"
                        "Whisper: {} (loaded={}, gpu={}, vad={}, ten_vad={}, gtcrn={})\n"
                        "Provider: {} | Fallback: {} | Languages: {} -> {}\n"
                        "DashScope key: {} (region={}, mt={}, chat={})\n"
                        "OpenCode key: {} | Model: {}\n"
                        "Audio: Mic={} | Peer={} | VAD={:.2f}/{:.2f} | EchoGuard={} (+{:.2f}) | PeerAuto={} | Cache={} ({}) | AutoClear={}s\n\n"
                        "=== Recent Logs ===\n{}",
                        sys.os_version, sys.os_build, sys.gpu_name, sys.gpu_vram_mb, sys.has_vulkan,
                        sys.cpu_threads, sys.has_avx2,
                        settings_.active_whisper_id, snap.whisper_loaded, settings_.whisper_use_gpu,
                        snap.silero_loaded, snap.ten_vad_loaded, snap.gtcrn_loaded,
                        core::provider_display_name(settings_.primary_provider),
                        core::fallback_display_name(settings_.fallback_provider),
                        settings_.my_language, settings_.target_language,
                        core::mask_secret(env_.dashscope_api_key), env_.dashscope_region,
                        env_.dashscope_mt_model, env_.dashscope_chat_model,
                        core::mask_secret(env_.opencode_api_key), env_.opencode_model,
                        snap.mic_status, snap.peer_status,
                        settings_.vad_threshold, settings_.peer_vad_threshold,
                        settings_.echo_guard_enabled, settings_.echo_guard_boost,
                        settings_.peer_auto_detect_lang,
                        settings_.translation_cache_enabled, snap.telemetry.cache_hits,
                        settings_.osc_auto_clear_sec,
                        core::log::format_recent(log_buf_, 300));
                    (void)ui.copy_text(bundle);
                    ui.toast("Copied Debug Bundle", "Secrets redacted automatically", toast_kind::success, 3.0f);
                }
            }

            if (ui.toggle("Save rotating vrc-rtt.log", settings_.file_log_enabled)) {
                if (settings_.file_log_enabled) { core::log::enable_file(core::paths::log_file()); }
                else { core::log::disable_file(); }
                (void)settings_.save(core::paths::settings_file());
            }
        }
    }

    // 3. Full Live Filterable Strata Log Console
    ui.log_view("##diag_logs", log_buf_, {0.0f, 0.0f});
}

} // namespace vrctt::ui
