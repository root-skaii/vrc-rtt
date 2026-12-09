#pragma once

#include "core/settings.hpp"
#include "core/vr_overlay_logic.hpp"
#include "pipeline/coordinator.hpp"
#include "platform/gpu.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace vrctt::ui {
class Theme;
}

namespace vrctt::platform {

enum class VrOverlayStatus : std::uint8_t {
    disabled            = 0,
    waiting_for_steamvr = 1,
    connected           = 2,
    error               = 3,
};

struct VrOverlayStateSnapshot {
    VrOverlayStatus status{VrOverlayStatus::disabled};
    bool            anchor_tracked{false};
    bool            grabbing{false};
    bool            input_system_ready{false};
    float           effective_alpha{0.0f};
    std::uint64_t   textures_submitted{0};
    std::string     message;
};

struct VrOffscreenRenderResult {
    bool          ok{false};
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::uint32_t non_empty_pixels{0};
    std::uint32_t diagnostics_count{0};
};

// Manages the out-of-process SteamVR (OpenVR IVROverlay) HUD panel, rendering via Strata onto an offscreen
// D3D11 texture on the shared device and submitting textures only when content changes.
class VrOverlay {
public:
    VrOverlay();
    ~VrOverlay();
    VrOverlay(const VrOverlay&)            = delete;
    VrOverlay& operator=(const VrOverlay&) = delete;

    void set_shared_device(std::shared_ptr<Gpu::SharedDevice> shared_gpu);
    void destroy();

    // Steps connection state, SteamVR events, dynamic anchoring, gaze fade, world grab, and dirty texture upload.
    void step(const pipeline::PipelineSnapshot& snap,
              core::Settings&                   settings,
              const ui::Theme&                  theme,
              bool                              force_redraw = false);

    // Triggers an immediate "Place in Front of Me" recenter on the next step (for World anchor).
    void request_recenter_world();
    // Marks the offscreen texture / panel transform dirty (call when user drags sliders or changes theme).
    void mark_dirty();
    // Triggers an immediate reconnect check if currently waiting/error.
    void request_reconnect();
    // Updates the VR Strata context theme when the app theme changes.
    void sync_theme(const ui::Theme& theme);

    // True when the main loop should wake faster (~60 Hz) for smooth follow, gaze fade, or world grab.
    [[nodiscard]] bool needs_fast_tick(const core::Settings& settings) const noexcept;
    [[nodiscard]] VrOverlayStateSnapshot state() const;

    // Test/diagnostic helper: renders a single VR HUD frame into the offscreen D3D11 texture (no SteamVR needed)
    // and reads back pixel statistics via a staging texture.
    [[nodiscard]] VrOffscreenRenderResult render_offscreen_test(const pipeline::PipelineSnapshot& snap,
                                                                const core::Settings&             settings,
                                                                const ui::Theme&                  theme);

    // Invoked when in-VR grab or "Place in Front of Me" updates `settings` so the host can persist settings.ini.
    std::function<void()> on_settings_changed;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vrctt::platform
