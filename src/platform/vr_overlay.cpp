#include "platform/vr_overlay.hpp"

#include "core/log.hpp"
#include "strata/backend/d3d11.hpp"
#include "strata/backend/openvr.hpp"
#include "strata/context.hpp"
#include "strata/frame.hpp"
#include "ui/fonts.hpp"
#include "ui/hud_feed.hpp"
#include "ui/theme.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <vector>

namespace vrctt::platform {

namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr std::uint32_t k_vr_tex_w = 800;
constexpr std::uint32_t k_vr_tex_h = 420;
constexpr float         k_vr_scale = 1.25f;

[[nodiscard]] bool nearly_equal(float a, float b, float eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

[[nodiscard]] bool panel_changed_meaningfully(const strata::vr_panel& a, const strata::vr_panel& b) noexcept
{
    return a.effective_anchor() != b.effective_anchor() ||
           a.show_lasers != b.show_lasers ||
           a.sort_order != b.sort_order ||
           !nearly_equal(a.width_meters, b.width_meters) ||
           !nearly_equal(a.curvature, b.curvature) ||
           !nearly_equal(a.pose.position.x, b.pose.position.x) ||
           !nearly_equal(a.pose.position.y, b.pose.position.y) ||
           !nearly_equal(a.pose.position.z, b.pose.position.z) ||
           !nearly_equal(a.pose.orientation.x, b.pose.orientation.x) ||
           !nearly_equal(a.pose.orientation.y, b.pose.orientation.y) ||
           !nearly_equal(a.pose.orientation.z, b.pose.orientation.z) ||
           !nearly_equal(a.pose.orientation.w, b.pose.orientation.w);
}

} // namespace

struct VrOverlay::Impl {
    std::shared_ptr<Gpu::SharedDevice> shared_gpu;
    Gpu                                gpu;
    ComPtr<ID3D11Texture2D>            texture;
    ComPtr<ID3D11RenderTargetView>     rtv;
    std::optional<strata::context>     ui;
    bool                               surface_ready{false};

    strata::vr_overlay      overlay;
    VrOverlayStatus         status{VrOverlayStatus::disabled};
    std::string             status_msg{"Disabled"};
    std::uint64_t           textures_submitted{0};
    std::uint32_t           diag_count{0};

    core::VrAnchorMode      last_anchor{core::VrAnchorMode::face_rigid};
    core::VrSmoothFollower  smooth_follower;
    core::VrWorldGrabber    grabber;

    bool                    dirty_panel{true};
    bool                    dirty_texture{true};
    bool                    recenter_world_req{false};
    bool                    reconnect_req{false};
    bool                    last_grab_armed{false};
    bool                    last_grabbing{false};
    int                     last_font_delta{0};
    std::size_t             last_feed_sig{0};
    int                     settle_frames{0};

    float                   smoothed_alpha{0.90f};
    float                   applied_alpha{-1.0f};
    strata::vr_panel        applied_panel{};
    bool                    has_applied_panel{false};

    Clock::time_point       last_probe_tp{};
    Clock::time_point       last_step_tp{};
    Clock::time_point       last_activity_tp{Clock::now()};

    bool ensure_surface(const ui::Theme& theme)
    {
        if (surface_ready) { return true; }

        if (!gpu.use_shared_device(shared_gpu)) {
            if (!gpu.create_device()) {
                status_msg = "Failed to acquire D3D11 device for VR overlay";
                return false;
            }
        }

        auto created = ui::create_context(theme.style(), k_vr_scale);
        if (!created) {
            status_msg = "Failed to create Strata UI context for VR overlay";
            return false;
        }
        ui.emplace(std::move(*created));
        ui->set_diagnostics({
            .report = [](void* user, const strata::diagnostic& d) noexcept {
                if (auto* self = static_cast<Impl*>(user)) { ++self->diag_count; }
                core::log::warn("VR", "Strata VR HUD diagnostic ({}): {}", static_cast<int>(d.kind), d.message);
            },
            .user = this,
        });

        if (!gpu.create_renderer(*ui)) {
            ui.reset();
            status_msg = "Failed to create D3D11 renderer for VR overlay";
            return false;
        }
        gpu.renderer().set_state_restore(true);

        D3D11_TEXTURE2D_DESC td{};
        td.Width            = k_vr_tex_w;
        td.Height           = k_vr_tex_h;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        ID3D11Device* dev = gpu.device();
        if (dev == nullptr ||
            FAILED(dev->CreateTexture2D(&td, nullptr, &texture)) ||
            FAILED(dev->CreateRenderTargetView(texture.Get(), nullptr, &rtv))) {
            rtv.Reset();
            texture.Reset();
            ui.reset();
            status_msg = "Failed to create offscreen VR overlay texture";
            return false;
        }

        surface_ready = true;
        dirty_texture = true;
        return true;
    }

    void destroy_surface() noexcept
    {
        rtv.Reset();
        texture.Reset();
        ui.reset();
        surface_ready = false;
    }

    void disconnect_overlay(VrOverlayStatus next_status, std::string msg) noexcept
    {
        if (overlay.valid()) {
            overlay.hide();
            overlay.destroy();
        }
        grabber.reset();
        smooth_follower.reset();
        has_applied_panel = false;
        applied_alpha     = -1.0f;
        status            = next_status;
        status_msg        = std::move(msg);
    }

    bool render_hud_to_texture(const pipeline::PipelineSnapshot& snap,
                               const core::Settings&             settings,
                               const ui::Theme&                  theme,
                               bool                              grab_armed,
                               bool                              grabbing)
    {
        if (!surface_ready || !ui || texture == nullptr || rtv == nullptr) { return false; }

        strata::input_state in{};
        in.display_size = {static_cast<float>(k_vr_tex_w), static_cast<float>(k_vr_tex_h)};
        in.delta_time   = 1.0f / 60.0f;

        ui->begin_frame(in);
        const ui::FontSet fonts{};
        ui::VrHudStyle    style{};
        style.font_delta   = settings.vr_overlay_font_delta;
        style.auto_scroll  = true;
        style.grab_armed   = grab_armed;
        style.grabbing     = grabbing;
        style.anchor_badge = core::vr_anchor_short_badge(settings.vr_overlay_anchor);
        if (grab_armed && !grabbing) {
            style.hint_badge = "World · Grab Ready";
        }
        ui::draw_vr_hud_card(*ui, theme, fonts, snap, style, last_feed_sig, settle_frames);
        ui->end_frame();

        const bool atlas_grew = ui->font().resized();
        if (ui->font().dirty()) {
            (void)strata::sync_font_atlas(*ui, gpu.renderer());
            if (atlas_grew) {
                ui->invalidate();
                return false;
            }
        }

        ID3D11DeviceContext* ctx = gpu.context();
        if (ctx == nullptr) { return false; }

        std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> old_rtv{};
        ID3D11DepthStencilView* old_dsv = nullptr;
        ctx->OMGetRenderTargets(static_cast<UINT>(old_rtv.size()), old_rtv.data(), &old_dsv);

        ID3D11RenderTargetView* target = rtv.Get();
        constexpr float         clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        ctx->OMSetRenderTargets(1, &target, nullptr);
        ctx->ClearRenderTargetView(target, clear);

        D3D11_VIEWPORT vp{};
        vp.Width    = static_cast<float>(k_vr_tex_w);
        vp.Height   = static_cast<float>(k_vr_tex_h);
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);

        gpu.renderer().render(ui->render_data());

        ctx->OMSetRenderTargets(static_cast<UINT>(old_rtv.size()), old_rtv.data(), old_dsv);
        for (ID3D11RenderTargetView* r : old_rtv) {
            if (r != nullptr) { r->Release(); }
        }
        if (old_dsv != nullptr) { old_dsv->Release(); }
        return true;
    }

    [[nodiscard]] strata::vr_panel build_panel(const core::Settings& settings, const strata::vr_pose& pose) const noexcept
    {
        const auto&      cfg = settings.active_vr_transform();
        strata::vr_panel p{};
        p.pose         = pose;
        p.width_meters = std::clamp(cfg.width_m, 0.12f, 2.50f);
        p.anchor       = core::to_strata_anchor(settings.vr_overlay_anchor);
        p.alpha        = std::clamp(smoothed_alpha, 0.0f, 1.0f);
        p.curvature    = std::clamp(cfg.curvature, 0.0f, 0.85f);
        p.sort_order   = 10;
        p.show_lasers  = (settings.vr_overlay_anchor == core::VrAnchorMode::world && settings.vr_overlay_world_grab);
        return p;
    }
};

VrOverlay::VrOverlay() : impl_{std::make_unique<Impl>()} {}

VrOverlay::~VrOverlay()
{
    destroy();
}

void VrOverlay::set_shared_device(std::shared_ptr<Gpu::SharedDevice> shared_gpu)
{
    impl_->shared_gpu = std::move(shared_gpu);
}

void VrOverlay::destroy()
{
    if (!impl_) { return; }
    impl_->disconnect_overlay(VrOverlayStatus::disabled, "Disabled");
    impl_->destroy_surface();
}

void VrOverlay::request_recenter_world()
{
    impl_->recenter_world_req = true;
}

void VrOverlay::mark_dirty()
{
    impl_->dirty_panel   = true;
    impl_->dirty_texture = true;
}

void VrOverlay::request_reconnect()
{
    impl_->reconnect_req = true;
}

void VrOverlay::sync_theme(const ui::Theme& theme)
{
    if (impl_->ui) {
        impl_->ui->theme() = theme.style();
        impl_->ui->invalidate();
        impl_->dirty_texture = true;
    }
}

bool VrOverlay::needs_fast_tick(const core::Settings& settings) const noexcept
{
    if (!settings.vr_overlay_enabled || impl_->status != VrOverlayStatus::connected) { return false; }
    if (settings.vr_overlay_anchor == core::VrAnchorMode::face_smooth) { return true; }
    if (settings.vr_overlay_anchor == core::VrAnchorMode::world && settings.vr_overlay_world_grab) { return true; }
    if ((settings.vr_overlay_anchor == core::VrAnchorMode::left_arm ||
         settings.vr_overlay_anchor == core::VrAnchorMode::right_arm) &&
        settings.vr_overlay_gaze_fade) {
        return true;
    }
    if (settings.vr_overlay_auto_hide_sec > 0) { return true; }
    return false;
}

VrOverlayStateSnapshot VrOverlay::state() const
{
    return {
        .status             = impl_->status,
        .anchor_tracked     = impl_->overlay.valid() && impl_->overlay.anchor_tracked(),
        .grabbing           = impl_->grabber.grabbing(),
        .input_system_ready = impl_->overlay.valid() && impl_->overlay.input_system_ready(),
        .effective_alpha    = impl_->smoothed_alpha,
        .textures_submitted = impl_->textures_submitted,
        .message            = impl_->status_msg,
    };
}

void VrOverlay::step(const pipeline::PipelineSnapshot& snap,
                     core::Settings&                   settings,
                     const ui::Theme&                  theme,
                     bool                              force_redraw)
{
    const auto now = Clock::now();

    if (!settings.vr_overlay_enabled) {
        if (impl_->status != VrOverlayStatus::disabled) {
            impl_->disconnect_overlay(VrOverlayStatus::disabled, "Disabled");
        }
        return;
    }

    // 1. Connect lazily without ever auto-launching SteamVR.
    if (!impl_->overlay.valid()) {
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - impl_->last_probe_tp).count();
        const long long retry_ms = (impl_->status == VrOverlayStatus::error) ? 3000 : 1500;
        if (!impl_->reconnect_req && impl_->last_probe_tp != Clock::time_point{} && elapsed_ms < retry_ms) {
            return;
        }
        impl_->reconnect_req = false;
        impl_->last_probe_tp = now;

        if (!strata::openvr_runtime_active()) {
            impl_->status     = VrOverlayStatus::waiting_for_steamvr;
            impl_->status_msg = "Waiting for SteamVR (vrserver.exe not running)";
            return;
        }

        if (!impl_->ensure_surface(theme)) {
            impl_->status = VrOverlayStatus::error;
            core::log::warn("VR", "VR overlay surface init failed: {}", impl_->status_msg);
            return;
        }

        impl_->smoothed_alpha = std::clamp(settings.vr_overlay_opacity, 0.05f, 1.0f);
        const strata::vr_pose  init_pose = core::compose_vr_pose(settings.active_vr_transform());
        const strata::vr_panel init_panel = impl_->build_panel(settings, init_pose);
        if (!impl_->overlay.create("vrc-rtt.hud", "VRC-RTT Translator", init_panel)) {
            impl_->status     = VrOverlayStatus::error;
            impl_->status_msg = std::format("SteamVR attach failed: {}", impl_->overlay.last_error());
            core::log::warn("VR", "{}", impl_->status_msg);
            return;
        }

        impl_->overlay.show();
        impl_->status            = VrOverlayStatus::connected;
        impl_->status_msg        = "Connected to SteamVR";
        impl_->last_anchor       = settings.vr_overlay_anchor;
        impl_->last_step_tp      = now;
        impl_->last_activity_tp  = now;
        impl_->has_applied_panel = true;
        impl_->applied_panel     = init_panel;
        impl_->applied_alpha     = init_panel.alpha;
        impl_->dirty_panel       = true;
        impl_->dirty_texture     = true;
        impl_->smooth_follower.reset();
        impl_->grabber.reset();
        core::log::info("VR", "SteamVR overlay attached (anchor={}, input_system={})",
                        core::vr_anchor_display_name(settings.vr_overlay_anchor),
                        impl_->overlay.input_system_ready());
    }

    // 2. Drain SteamVR events (handles clean quit + controller role changes).
    if (!impl_->overlay.poll_events()) {
        core::log::info("VR", "SteamVR requested quit; detaching VR overlay cleanly");
        impl_->disconnect_overlay(VrOverlayStatus::waiting_for_steamvr, "SteamVR closed — waiting to reconnect");
        impl_->last_probe_tp = now;
        return;
    }

    float dt = 0.016f;
    if (impl_->last_step_tp != Clock::time_point{}) {
        dt = std::clamp(std::chrono::duration<float>(now - impl_->last_step_tp).count(), 0.001f, 0.2f);
    }
    impl_->last_step_tp = now;

    // 3. Refresh tracked poses & controller ray intersections.
    impl_->overlay.update_controllers();

    if (settings.vr_overlay_anchor != impl_->last_anchor) {
        impl_->last_anchor = settings.vr_overlay_anchor;
        impl_->smooth_follower.reset();
        impl_->grabber.reset();
        impl_->dirty_panel   = true;
        impl_->dirty_texture = true;
    }

    // 4. Handle "Place in Front of Me" recenter request (World anchor).
    if (impl_->recenter_world_req) {
        impl_->recenter_world_req = false;
        std::optional<strata::vr_pose> hmd = impl_->overlay.hmd_pose();
        if (!hmd) {
            if (const auto fallback = strata::vr_pose_in_front_of_hmd(1.25f)) {
                auto& wcfg = settings.vr_transforms[static_cast<std::size_t>(core::VrAnchorMode::world)];
                wcfg       = core::extract_world_transform(*fallback, wcfg.width_m, wcfg.curvature);
                impl_->dirty_panel = true;
                if (on_settings_changed) { on_settings_changed(); }
            }
        } else {
            const strata::vr_pose placed = core::place_in_front_of_hmd(*hmd, 1.25f, -0.15f);
            auto& wcfg = settings.vr_transforms[static_cast<std::size_t>(core::VrAnchorMode::world)];
            wcfg       = core::extract_world_transform(placed, wcfg.width_m, wcfg.curvature);
            impl_->dirty_panel = true;
            if (on_settings_changed) { on_settings_changed(); }
        }
    }

    // 5. Resolve active panel pose + World grab-to-move.
    const bool grab_armed = (settings.vr_overlay_anchor == core::VrAnchorMode::world && settings.vr_overlay_world_grab);
    strata::vr_pose desired_pose = core::compose_vr_pose(settings.active_vr_transform());

    if (settings.vr_overlay_anchor == core::VrAnchorMode::face_smooth) {
        if (const auto hmd = impl_->overlay.hmd_pose()) {
            desired_pose = impl_->smooth_follower.step(*hmd, settings.active_vr_transform(), dt,
                                                       settings.vr_overlay_smooth_speed);
        }
    } else if (settings.vr_overlay_anchor == core::VrAnchorMode::world) {
        std::array<core::VrGrabController, 2> gc{};
        const auto ctrls = impl_->overlay.controllers();
        for (std::size_t i = 0; i < std::min<std::size_t>(ctrls.size(), 2); ++i) {
            gc[i].tracked     = ctrls[i].tracked;
            gc[i].aim         = ctrls[i].aim;
            gc[i].hit         = ctrls[i].hit;
            gc[i].grab_button = ctrls[i].trigger_down || ctrls[i].grip_down;
            gc[i].joystick_y  = ctrls[i].joystick.y;
        }
        const auto grab_res = impl_->grabber.step(grab_armed, gc, desired_pose, dt);
        if (grab_res.pose_changed) {
            desired_pose = grab_res.pose;
            auto& wcfg   = settings.vr_transforms[static_cast<std::size_t>(core::VrAnchorMode::world)];
            wcfg         = core::extract_world_transform(desired_pose, wcfg.width_m, wcfg.curvature);
            impl_->dirty_panel = true;
        }
        if (grab_res.just_released && on_settings_changed) {
            on_settings_changed();
        }
    }

    const strata::vr_panel desired_panel = impl_->build_panel(settings, desired_pose);
    if (impl_->dirty_panel || !impl_->has_applied_panel ||
        panel_changed_meaningfully(impl_->applied_panel, desired_panel)) {
        impl_->overlay.set_panel(desired_panel);
        impl_->applied_panel     = desired_panel;
        impl_->has_applied_panel = true;
        impl_->applied_alpha     = desired_panel.alpha;
        impl_->dirty_panel       = false;
    }

    // 6. Dynamic opacity: Wrist Gaze-Fade + optional Auto-Hide after silence.
    const std::size_t cur_sig = ui::hud_feed_signature(snap);
    if (cur_sig != impl_->last_feed_sig || snap.mic_speaking) {
        impl_->last_activity_tp = now;
    }

    float target_alpha = std::clamp(settings.vr_overlay_opacity, 0.05f, 1.0f);
    if ((settings.vr_overlay_anchor == core::VrAnchorMode::left_arm ||
         settings.vr_overlay_anchor == core::VrAnchorMode::right_arm) &&
        settings.vr_overlay_gaze_fade) {
        const auto ovl_w = impl_->overlay.overlay_world_pose();
        const auto hmd_w = impl_->overlay.hmd_pose();
        if (ovl_w && hmd_w) {
            const float dot = strata::vr_facing_hmd_dot(*ovl_w, *hmd_w);
            target_alpha    = core::compute_gaze_fade_target(dot, target_alpha, settings.vr_overlay_gaze_min_opacity);
        }
    }

    if (settings.vr_overlay_auto_hide_sec > 0 && !grab_armed && !impl_->grabber.grabbing()) {
        const float silent_s = std::chrono::duration<float>(now - impl_->last_activity_tp).count();
        if (silent_s >= static_cast<float>(settings.vr_overlay_auto_hide_sec)) {
            target_alpha = 0.0f;
        }
    }

    impl_->smoothed_alpha = core::exp_smooth(impl_->smoothed_alpha, target_alpha, dt, 10.0f);
    if (std::fabs(impl_->smoothed_alpha - impl_->applied_alpha) > 0.004f) {
        impl_->overlay.set_alpha(impl_->smoothed_alpha);
        impl_->applied_alpha = impl_->smoothed_alpha;
    }

    // Update human-readable status message.
    if (!impl_->overlay.anchor_tracked()) {
        impl_->status_msg = std::format("Connected — {} not tracked",
                                        core::vr_anchor_short_badge(settings.vr_overlay_anchor));
    } else if (impl_->grabber.grabbing()) {
        impl_->status_msg = "Connected — Moving World Overlay";
    } else {
        impl_->status_msg = std::format("Connected ({})", core::vr_anchor_short_badge(settings.vr_overlay_anchor));
    }

    // 7. Dirty-only texture rendering & submission (~0% GPU overhead while idle).
    const bool grabbing_now = impl_->grabber.grabbing();
    const bool ui_state_changed =
        (grab_armed != impl_->last_grab_armed) ||
        (grabbing_now != impl_->last_grabbing) ||
        (settings.vr_overlay_font_delta != impl_->last_font_delta);

    if (force_redraw || impl_->dirty_texture || ui_state_changed ||
        cur_sig != impl_->last_feed_sig || impl_->settle_frames > 0) {
        impl_->last_grab_armed = grab_armed;
        impl_->last_grabbing   = grabbing_now;
        impl_->last_font_delta = settings.vr_overlay_font_delta;
        if (impl_->render_hud_to_texture(snap, settings, theme, grab_armed, grabbing_now)) {
            impl_->overlay.submit_texture(impl_->texture.Get());
            ++impl_->textures_submitted;
            impl_->dirty_texture = false;
        }
    }
}

VrOffscreenRenderResult VrOverlay::render_offscreen_test(const pipeline::PipelineSnapshot& snap,
                                                         const core::Settings&             settings,
                                                         const ui::Theme&                  theme)
{
    VrOffscreenRenderResult out{};
    impl_->diag_count = 0;
    if (!impl_->ensure_surface(theme)) {
        return out;
    }

    // Render 2 passes so any dynamic font atlas growth settles cleanly.
    for (int pass = 0; pass < 2; ++pass) {
        if (impl_->render_hud_to_texture(snap, settings, theme, false, false)) {
            break;
        }
    }

    ID3D11Device*        dev = impl_->gpu.device();
    ID3D11DeviceContext* ctx = impl_->gpu.context();
    if (dev == nullptr || ctx == nullptr || impl_->texture == nullptr) { return out; }

    D3D11_TEXTURE2D_DESC sd{};
    impl_->texture->GetDesc(&sd);
    sd.Usage          = D3D11_USAGE_STAGING;
    sd.BindFlags      = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &staging))) { return out; }

    ctx->CopyResource(staging.Get(), impl_->texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) { return out; }

    std::uint32_t non_empty = 0;
    const auto*   base      = static_cast<const std::uint8_t*>(mapped.pData);
    for (std::uint32_t y = 0; y < sd.Height; ++y) {
        const std::uint8_t* row = base + static_cast<std::size_t>(y) * mapped.RowPitch;
        for (std::uint32_t x = 0; x < sd.Width; ++x) {
            const std::uint8_t a = row[x * 4 + 3];
            if (a > 0) { ++non_empty; }
        }
    }
    ctx->Unmap(staging.Get(), 0);

    out.ok                = (non_empty > 0);
    out.width             = sd.Width;
    out.height            = sd.Height;
    out.non_empty_pixels  = non_empty;
    out.diagnostics_count = impl_->diag_count;
    return out;
}

} // namespace vrctt::platform
