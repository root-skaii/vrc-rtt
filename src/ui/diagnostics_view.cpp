#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/paths.hpp"

#include <format>

namespace vrctt::ui {

using namespace strata;

void Shell::draw_diagnostics_view(Painter& p, const pipeline::PipelineSnapshot& snap)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();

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
