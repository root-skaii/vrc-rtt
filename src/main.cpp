#include "core/crash.hpp"
#include "core/env.hpp"
#include "core/glossary.hpp"
#include "core/log.hpp"
#include "core/models.hpp"
#include "core/paths.hpp"
#include "core/settings.hpp"
#include "pipeline/coordinator.hpp"
#include "platform/gpu.hpp"
#include "platform/hud_window.hpp"
#include "platform/instance.hpp"
#include "platform/vr_overlay.hpp"
#include "platform/window.hpp"
#include "strata/frame.hpp"
#include "ui/fonts.hpp"
#include "ui/shell.hpp"
#include "ui/theme.hpp"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

using namespace vrctt;

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    core::crash::install();
    if (!platform::instance::acquire_or_activate_existing()) {
        return 0;
    }

    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    (void)::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Keep real-time audio/UI responsive even when VRChat is foreground fullscreen.
    ::SetPriorityClass(::GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    PROCESS_POWER_THROTTLING_STATE throttle{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                            PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0};
    ::SetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &throttle, sizeof(throttle));

    core::Settings settings;
    (void)settings.load(core::paths::settings_file());
    if (settings.file_log_enabled) {
        core::log::enable_file(core::paths::log_file());
    }

    core::EnvConfig env = core::load_env();
    core::Glossary  glossary = core::Glossary::defaults();
    (void)glossary.load(core::paths::glossary_file());

    core::ModelManager models;
    // Auto-heal stale/deleted active S2T model IDs on startup if another compatible model is installed.
    {
        const std::string resolved_mic  = models.resolve_asr_model(settings.my_language, settings.active_whisper_id);
        const std::string resolved_peer = models.resolve_asr_model(settings.target_language, settings.effective_peer_asr_id());
        const std::string next_peer_id  = (resolved_peer == resolved_mic) ? std::string{} : resolved_peer;
        if (resolved_mic != settings.active_whisper_id || next_peer_id != settings.active_peer_asr_id) {
            core::log::info("ASR", "Startup S2T reconciliation: mic={} -> {}, peer={} -> {}",
                            settings.active_whisper_id, resolved_mic,
                            settings.effective_peer_asr_id(), resolved_peer);
            settings.active_whisper_id  = resolved_mic;
            settings.active_peer_asr_id = next_peer_id;
            settings.save_current_pair_profile();
            (void)settings.save(core::paths::settings_file());
        }
    }
    ui::Theme          theme;

    platform::Gpu   gpu;
    std::atomic<bool> dev_ok{false};
    std::jthread    prewarm{[&] {
        dev_ok.store(gpu.create_device(), std::memory_order_release);
    }};

    platform::Window win;
    if (!win.create({.title = "VRC-RTT", .width = settings.window_w, .height = settings.window_h})) {
        platform::instance::release();
        return 1;
    }

    {
        const strata::color bg = theme.pal().window;
        win.show_blank((static_cast<std::uint32_t>(bg.r) << 16) | (static_cast<std::uint32_t>(bg.g) << 8) | bg.b);
    }

    auto created = ui::create_context(theme.style(), win.dpi_scale() * static_cast<float>(settings.ui_scale_pct) / 100.0f);
    if (prewarm.joinable()) { prewarm.join(); }
    if (!created || !dev_ok.load(std::memory_order_acquire) || !gpu.create_swap_chain(win.handle())) {
        ::MessageBoxW(nullptr, L"VRC-RTT failed to initialize Direct3D 11 or fonts.", L"VRC-RTT", MB_ICONERROR);
        platform::instance::release();
        return 1;
    }

    strata::context ui{std::move(*created)};
    ui.set_clipboard(win.input().clipboard());
    ui.set_diagnostics({
        .report = [](void*, const strata::diagnostic& d) noexcept {
            core::log::warn("UI", "Strata diagnostic ({}): {}", static_cast<int>(d.kind), d.message);
        },
        .user = nullptr,
    });
    if (!gpu.create_renderer(ui)) {
        platform::instance::release();
        return 1;
    }
    win.set_dark_frame(theme.dark());
    win.set_logical_scale(ui.scale());

    platform::HudWindow hud;
    (void)hud.create(gpu.shared_device(), theme, settings.hud_x, settings.hud_y,
                     settings.hud_w, settings.hud_h, settings.hud_opacity, settings.hud_click_through);
    hud.set_auto_scroll(settings.hud_auto_scroll);
    hud.set_font_delta(settings.hud_font_delta);
    hud.get_bounds(settings.hud_x, settings.hud_y, settings.hud_w, settings.hud_h);
    hud.set_visible(settings.show_hud);

    platform::VrOverlay vr_overlay;
    vr_overlay.set_shared_device(gpu.shared_device());
    vr_overlay.on_settings_changed = [&] {
        (void)settings.save(core::paths::settings_file());
    };

    auto persist_bounds = [&] {
        const auto [lw, lh] = win.logical_size();
        if (lw >= 760 && lh >= 480) {
            settings.window_w = lw;
            settings.window_h = lh;
        }
        hud.get_bounds(settings.hud_x, settings.hud_y, settings.hud_w, settings.hud_h);
        (void)settings.save(core::paths::settings_file());
    };
    win.on_bounds_changed = persist_bounds;
    hud.on_bounds_changed = persist_bounds;
    hud.on_auto_scroll_changed = [&](bool on) {
        settings.hud_auto_scroll = on;
        (void)settings.save(core::paths::settings_file());
    };
    hud.on_click_through_changed = [&](bool on) {
        settings.hud_click_through = on;
        (void)settings.save(core::paths::settings_file());
    };
    hud.on_font_delta_changed = [&](int d) {
        settings.hud_font_delta = d;
        (void)settings.save(core::paths::settings_file());
    };

    pipeline::Coordinator coord{settings, env, glossary, models};
    core::log::set_waker(win.waker());
    coord.start(win.waker());

    ui::Shell shell{win, hud, theme, settings, env, glossary, models, coord, &vr_overlay};
    shell.init_gpu_assets(gpu.renderer());
    win.hit_test = [&](strata::vec2 pt) { return shell.hit_test(pt); };

    auto step_frame = [&](bool force_draw) {
        if (const float dpi = win.take_dpi_change(); dpi > 0.0f) {
            const float target = dpi * static_cast<float>(settings.ui_scale_pct) / 100.0f;
            if (target != ui.scale() && ui.set_scale(target)) { gpu.update_atlas(ui); }
        }
        if (win.take_resized()) {
            gpu.resize();
            ui.invalidate();
        }
        win.set_logical_scale(ui.scale());

        strata::input_state in = win.input().new_frame();
        ui.begin_frame(in);
        shell.frame(ui);
        strata::end_frame(ui, win.input());

        if (const int pct = shell.take_scale_request(); pct > 0) {
            const float target = win.dpi_scale() * static_cast<float>(pct) / 100.0f;
            if (ui.set_scale(target)) { gpu.update_atlas(ui); }
        }

        const bool atlas_grew = ui.font().resized();
        if (ui.font().dirty()) {
            (void)strata::sync_font_atlas(ui, gpu.renderer());
            if (atlas_grew) { ui.invalidate(); }
        }

        if (!atlas_grew && (force_draw || !ui.frame_unchanged())) {
            if (!gpu.present(ui, theme.pal().window)) {
                shell.release_gpu_assets();
                if (gpu.recreate(ui)) {
                    shell.init_gpu_assets(gpu.renderer());
                }
            }
        }

        const pipeline::PipelineSnapshot live_snap = (hud.visible() || settings.vr_overlay_enabled)
            ? coord.snapshot()
            : pipeline::PipelineSnapshot{};
        if (hud.visible()) {
            if (!hud.step(live_snap, theme, force_draw)) {
                settings.show_hud = false;
                persist_bounds();
            }
        }
        vr_overlay.step(live_snap, settings, theme, false);
    };

    win.on_live_resize = [&] {
        gpu.resize();
        gpu.set_immediate(true);
        step_frame(true);
        gpu.set_immediate(false);
    };

    win.show();
    step_frame(true);

    while (!win.closed()) {
        if (!platform::Window::pump_messages()) { break; }
        if (win.closed()) { break; }

        if (win.minimized()) {
            if (hud.visible() || settings.vr_overlay_enabled) {
                const auto snap = coord.snapshot();
                if (hud.visible()) { (void)hud.step(snap, theme, false); }
                vr_overlay.step(snap, settings, theme, false);
            }
            const DWORD min_wait = vr_overlay.needs_fast_tick(settings)
                ? 16u
                : ((hud.visible() || settings.vr_overlay_enabled) ? 50u : 250u);
            platform::Window::wait_messages(min_wait);
            continue;
        }

        const bool had_activity = win.take_activity();
        step_frame(had_activity && !ui.can_idle());

        if (ui.can_idle() && !had_activity) {
            const strata::f64 next_s = ui.next_wake_seconds();
            DWORD wait_ms = (next_s == strata::no_deadline)
                ? (settings.mic_mode != core::MicCaptureMode::voice_activity ? 40u : 250u)
                : static_cast<DWORD>(std::clamp(std::ceil(next_s * 1000.0), 1.0, 250.0));
            if (vr_overlay.needs_fast_tick(settings)) {
                wait_ms = std::min<DWORD>(wait_ms, 16u);
            } else if (settings.vr_overlay_enabled) {
                wait_ms = std::min<DWORD>(wait_ms, 50u);
            }
            platform::Window::wait_messages(wait_ms);
        } else {
            gpu.pace_to_display();
        }
    }

    // Persist window & HUD bounds cleanly on exit.
    persist_bounds();

    shell.release_gpu_assets(&gpu.renderer());
    core::log::set_waker({});
    coord.stop();
    vr_overlay.destroy();
    hud.destroy();
    core::log::disable_file();
    platform::instance::release();
    ::CoUninitialize();
    return 0;
}
