#pragma once

#include "strata/backend/vr_types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace vrctt::core {

enum class VrAnchorMode : std::uint8_t {
    face_rigid  = 0, // Compositor HMD-locked (zero latency)
    face_smooth = 1, // World-space smooth-damped head follow
    left_arm    = 2, // Attached to left VR controller
    right_arm   = 3, // Attached to right VR controller
    world       = 4, // Fixed in playspace (supports in-VR grab-to-move)
};

enum class VrArmPreset : std::uint8_t {
    inner_wrist  = 0, // Facing inward like checking a wristwatch
    back_of_hand = 1, // Floating slightly above the back of the hand
};

struct VrTransformConfig {
    float pos_x{0.0f};
    float pos_y{-0.22f};
    float pos_z{-1.10f};
    float rot_pitch{10.0f}; // degrees (X)
    float rot_yaw{0.0f};    // degrees (Y)
    float rot_roll{0.0f};   // degrees (Z)
    float width_m{0.65f};
    float curvature{0.18f};
};

[[nodiscard]] const char* vr_anchor_display_name(VrAnchorMode mode) noexcept;
[[nodiscard]] const char* vr_anchor_short_badge(VrAnchorMode mode) noexcept;
[[nodiscard]] strata::vr_anchor to_strata_anchor(VrAnchorMode mode) noexcept;

[[nodiscard]] VrTransformConfig default_vr_transform(VrAnchorMode mode) noexcept;
[[nodiscard]] VrTransformConfig vr_arm_preset(VrAnchorMode mode, VrArmPreset preset) noexcept;

[[nodiscard]] strata::vr_pose compose_vr_pose(const VrTransformConfig& cfg) noexcept;
[[nodiscard]] strata::vr_vec3 vr_euler_deg_from_quat(strata::vr_quat q) noexcept; // returns {pitch, yaw, roll} in degrees
[[nodiscard]] VrTransformConfig extract_world_transform(const strata::vr_pose& world_pose,
                                                        float                  width_m,
                                                        float                  curvature) noexcept;

// Computes a horizon-level world pose in front of `hmd` at distance `distance_m` and vertical offset `vertical_offset_m`.
[[nodiscard]] strata::vr_pose place_in_front_of_hmd(const strata::vr_pose& hmd,
                                                    float                  distance_m        = 1.25f,
                                                    float                  vertical_offset_m = -0.15f) noexcept;

// Computes target wrist/arm gaze-fade opacity in [min_opacity, base_opacity].
// When `facing_dot <= low_dot`, returns `min_opacity`; when `facing_dot >= high_dot`, returns `base_opacity`.
[[nodiscard]] float compute_gaze_fade_target(float facing_dot,
                                             float base_opacity,
                                             float min_opacity,
                                             float low_dot  = 0.35f,
                                             float high_dot = 0.68f) noexcept;

// Exponentially smooths `current` toward `target` over `dt` seconds with rate `speed`.
[[nodiscard]] float exp_smooth(float current, float target, float dt, float speed) noexcept;

// Smooth-damped world-space follower for `VrAnchorMode::face_smooth`.
class VrSmoothFollower {
public:
    void reset() noexcept { initialized_ = false; }
    [[nodiscard]] bool initialized() const noexcept { return initialized_; }

    // Steps the follower toward `hmd` + local `cfg` offset. Snaps on first call after reset().
    [[nodiscard]] strata::vr_pose step(const strata::vr_pose&   hmd,
                                       const VrTransformConfig& cfg,
                                       float                    dt,
                                       float                    follow_speed = 6.0f) noexcept;

private:
    bool            initialized_{false};
    strata::vr_pose current_{};
};

// Minimal controller snapshot consumed by VrWorldGrabber (decoupled from OpenVR for unit tests).
struct VrGrabController {
    bool            tracked{};
    strata::vr_pose aim{};
    bool            hit{};
    bool            grab_button{}; // trigger or grip pressed
    float           joystick_y{};  // -1..1 for push/pull distance while holding
};

struct VrGrabStepResult {
    bool            grabbing{};
    bool            pose_changed{};
    bool            just_released{};
    int             hand_index{-1};
    strata::vr_pose pose{};
};

// State machine for grabbing and repositioning a world-space overlay with a VR controller.
class VrWorldGrabber {
public:
    void reset() noexcept;
    [[nodiscard]] bool grabbing() const noexcept { return active_hand_ >= 0; }
    [[nodiscard]] int  active_hand() const noexcept { return active_hand_; }

    [[nodiscard]] VrGrabStepResult step(bool                             grab_enabled,
                                        std::span<const VrGrabController> controllers,
                                        const strata::vr_pose&           current_panel_pose,
                                        float                            dt) noexcept;

private:
    int                  active_hand_{-1};
    strata::vr_pose      local_offset_{};
    std::array<bool, 2>  prev_button_{false, false};
};

} // namespace vrctt::core
