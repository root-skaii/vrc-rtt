#include "core/vr_overlay_logic.hpp"

#include <algorithm>
#include <cmath>

namespace vrctt::core {

namespace {

constexpr float k_rad_to_deg = 57.295779513082320876f;

[[nodiscard]] float smoothstep(float edge0, float edge1, float x) noexcept
{
    if (edge1 <= edge0) { return x >= edge1 ? 1.0f : 0.0f; }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

const char* vr_anchor_display_name(VrAnchorMode mode) noexcept
{
    switch (mode) {
    case VrAnchorMode::face_rigid:  return "Stick to Face (Rigid)";
    case VrAnchorMode::face_smooth: return "Follow Face (Smooth)";
    case VrAnchorMode::left_arm:    return "Left Arm / Wrist";
    case VrAnchorMode::right_arm:   return "Right Arm / Wrist";
    case VrAnchorMode::world:       return "Fixed in Space (World)";
    }
    return "Stick to Face (Rigid)";
}

const char* vr_anchor_short_badge(VrAnchorMode mode) noexcept
{
    switch (mode) {
    case VrAnchorMode::face_rigid:  return "Face";
    case VrAnchorMode::face_smooth: return "Follow";
    case VrAnchorMode::left_arm:    return "Left Arm";
    case VrAnchorMode::right_arm:   return "Right Arm";
    case VrAnchorMode::world:       return "World";
    }
    return "Face";
}

strata::vr_anchor to_strata_anchor(VrAnchorMode mode) noexcept
{
    switch (mode) {
    case VrAnchorMode::face_rigid:  return strata::vr_anchor::hmd;
    case VrAnchorMode::face_smooth: return strata::vr_anchor::world;
    case VrAnchorMode::left_arm:    return strata::vr_anchor::left_hand;
    case VrAnchorMode::right_arm:   return strata::vr_anchor::right_hand;
    case VrAnchorMode::world:       return strata::vr_anchor::world;
    }
    return strata::vr_anchor::hmd;
}

VrTransformConfig vr_arm_preset(VrAnchorMode mode, VrArmPreset preset) noexcept
{
    const float side = (mode == VrAnchorMode::right_arm) ? -1.0f : 1.0f;
    VrTransformConfig c{};
    c.width_m   = 0.28f;
    c.curvature = 0.0f;
    if (preset == VrArmPreset::back_of_hand) {
        c.pos_x     = 0.00f;
        c.pos_y     = 0.08f;
        c.pos_z     = 0.09f;
        c.rot_pitch = -55.0f;
        c.rot_yaw   = 0.0f;
        c.rot_roll  = 0.0f;
    } else {
        // Inner wrist: readable when raising forearm slightly toward face
        c.pos_x     = 0.07f * side;
        c.pos_y     = 0.05f;
        c.pos_z     = 0.10f;
        c.rot_pitch = -30.0f;
        c.rot_yaw   = 55.0f * side;
        c.rot_roll  = 15.0f * side;
    }
    return c;
}

VrTransformConfig default_vr_transform(VrAnchorMode mode) noexcept
{
    switch (mode) {
    case VrAnchorMode::face_rigid:
        return {.pos_x = 0.0f, .pos_y = -0.22f, .pos_z = -1.10f,
                .rot_pitch = 10.0f, .rot_yaw = 0.0f, .rot_roll = 0.0f,
                .width_m = 0.65f, .curvature = 0.18f};
    case VrAnchorMode::face_smooth:
        return {.pos_x = 0.0f, .pos_y = -0.20f, .pos_z = -1.15f,
                .rot_pitch = 8.0f, .rot_yaw = 0.0f, .rot_roll = 0.0f,
                .width_m = 0.68f, .curvature = 0.18f};
    case VrAnchorMode::left_arm:
        return vr_arm_preset(VrAnchorMode::left_arm, VrArmPreset::inner_wrist);
    case VrAnchorMode::right_arm:
        return vr_arm_preset(VrAnchorMode::right_arm, VrArmPreset::inner_wrist);
    case VrAnchorMode::world:
        return {.pos_x = 0.0f, .pos_y = 1.35f, .pos_z = -1.25f,
                .rot_pitch = 0.0f, .rot_yaw = 0.0f, .rot_roll = 0.0f,
                .width_m = 0.72f, .curvature = 0.10f};
    }
    return {};
}

strata::vr_pose compose_vr_pose(const VrTransformConfig& cfg) noexcept
{
    return {
        {cfg.pos_x, cfg.pos_y, cfg.pos_z},
        strata::vr_quat_from_euler_deg(cfg.rot_pitch, cfg.rot_yaw, cfg.rot_roll),
    };
}

strata::vr_vec3 vr_euler_deg_from_quat(strata::vr_quat q) noexcept
{
    q = strata::vr_quat_normalize(q);
    // Intrinsic Y-X-Z rotation matrix entries
    const float r00 = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
    const float r02 = 2.0f * (q.x * q.z + q.w * q.y);
    const float r10 = 2.0f * (q.x * q.y + q.w * q.z);
    const float r11 = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
    const float r12 = 2.0f * (q.y * q.z - q.w * q.x);
    const float r20 = 2.0f * (q.x * q.z - q.w * q.y);
    const float r22 = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);

    const float sin_p = std::clamp(-r12, -1.0f, 1.0f);
    const float pitch = std::asin(sin_p);
    float       yaw   = 0.0f;
    float       roll  = 0.0f;
    if (std::fabs(std::cos(pitch)) > 1e-4f) {
        yaw  = std::atan2(r02, r22);
        roll = std::atan2(r10, r11);
    } else {
        yaw  = std::atan2(-r20, r00);
        roll = 0.0f;
    }
    return {pitch * k_rad_to_deg, yaw * k_rad_to_deg, roll * k_rad_to_deg};
}

VrTransformConfig extract_world_transform(const strata::vr_pose& world_pose,
                                          float                  width_m,
                                          float                  curvature) noexcept
{
    const strata::vr_vec3 euler = vr_euler_deg_from_quat(world_pose.orientation);
    return {
        .pos_x     = world_pose.position.x,
        .pos_y     = world_pose.position.y,
        .pos_z     = world_pose.position.z,
        .rot_pitch = euler.x,
        .rot_yaw   = euler.y,
        .rot_roll  = euler.z,
        .width_m   = width_m,
        .curvature = curvature,
    };
}

strata::vr_pose place_in_front_of_hmd(const strata::vr_pose& hmd,
                                      float                  distance_m,
                                      float                  vertical_offset_m) noexcept
{
    return strata::vr_pose_in_front_of(hmd, std::clamp(distance_m, 0.35f, 4.0f), vertical_offset_m);
}

float compute_gaze_fade_target(float facing_dot,
                               float base_opacity,
                               float min_opacity,
                               float low_dot,
                               float high_dot) noexcept
{
    const float lo = std::clamp(min_opacity, 0.0f, 1.0f);
    const float hi = std::clamp(base_opacity, lo, 1.0f);
    const float k  = smoothstep(low_dot, high_dot, facing_dot);
    return lo + (hi - lo) * k;
}

float exp_smooth(float current, float target, float dt, float speed) noexcept
{
    if (dt <= 0.0f || speed <= 0.0f) { return current; }
    const float alpha = 1.0f - std::exp(-dt * speed);
    return current + (target - current) * std::clamp(alpha, 0.0f, 1.0f);
}

strata::vr_pose VrSmoothFollower::step(const strata::vr_pose&   hmd,
                                       const VrTransformConfig& cfg,
                                       float                    dt,
                                       float                    follow_speed) noexcept
{
    // Target pose in world space: HMD * local offset (with roll flattened out on HMD so horizon stays comfortable).
    const strata::vr_vec3 hmd_euler = vr_euler_deg_from_quat(hmd.orientation);
    const float           clamped_p = std::clamp(hmd_euler.x, -45.0f, 45.0f);
    const strata::vr_pose level_hmd{
        hmd.position,
        strata::vr_quat_from_euler_deg(clamped_p, hmd_euler.y, 0.0f),
    };
    const strata::vr_pose target = strata::vr_pose_mul(level_hmd, compose_vr_pose(cfg));

    if (!initialized_ || dt <= 0.0f) {
        current_     = target;
        initialized_ = true;
        return current_;
    }

    const float t = std::clamp(1.0f - std::exp(-dt * std::max(0.5f, follow_speed)), 0.0f, 1.0f);
    current_.position = {
        current_.position.x + (target.position.x - current_.position.x) * t,
        current_.position.y + (target.position.y - current_.position.y) * t,
        current_.position.z + (target.position.z - current_.position.z) * t,
    };
    current_.orientation = strata::vr_quat_slerp(current_.orientation, target.orientation, t);
    return current_;
}

void VrWorldGrabber::reset() noexcept
{
    active_hand_ = -1;
    local_offset_ = {};
    prev_button_ = {false, false};
}

VrGrabStepResult VrWorldGrabber::step(bool                              grab_enabled,
                                      std::span<const VrGrabController> controllers,
                                      const strata::vr_pose&            current_panel_pose,
                                      float                             dt) noexcept
{
    VrGrabStepResult res{};
    res.pose = current_panel_pose;

    const std::size_t n = std::min<std::size_t>(controllers.size(), 2);

    if (!grab_enabled) {
        if (active_hand_ >= 0) {
            active_hand_      = -1;
            res.just_released = true;
        }
        for (std::size_t i = 0; i < n; ++i) { prev_button_[i] = controllers[i].grab_button; }
        return res;
    }

    // Continue active grab if hand is still tracked and holding the button.
    if (active_hand_ >= 0) {
        const std::size_t idx = static_cast<std::size_t>(active_hand_);
        if (idx < n && controllers[idx].tracked && controllers[idx].grab_button) {
            const auto& c = controllers[idx];
            // Joystick Y pushes/pulls panel along controller's local -Z axis while holding.
            if (dt > 0.0f && std::fabs(c.joystick_y) > 0.15f) {
                constexpr float push_speed_mps = 1.2f;
                local_offset_.position.z -= c.joystick_y * push_speed_mps * dt;
                local_offset_.position.z = std::clamp(local_offset_.position.z, -4.0f, -0.25f);
            }
            res.grabbing     = true;
            res.pose_changed = true;
            res.hand_index   = active_hand_;
            res.pose         = strata::vr_pose_mul(c.aim, local_offset_);
            for (std::size_t i = 0; i < n; ++i) { prev_button_[i] = controllers[i].grab_button; }
            return res;
        }
        // Released or tracking lost.
        active_hand_      = -1;
        res.just_released = true;
        for (std::size_t i = 0; i < n; ++i) { prev_button_[i] = controllers[i].grab_button; }
        return res;
    }

    // Start a new grab when a controller hits the overlay and presses grab_button (rising edge).
    for (std::size_t i = 0; i < n; ++i) {
        const auto& c       = controllers[i];
        const bool  pressed = c.grab_button && !prev_button_[i];
        if (c.tracked && c.hit && pressed) {
            active_hand_     = static_cast<int>(i);
            local_offset_    = strata::vr_pose_mul(strata::vr_pose_inverse(c.aim), current_panel_pose);
            res.grabbing     = true;
            res.hand_index   = active_hand_;
            res.pose         = current_panel_pose;
            break;
        }
    }

    for (std::size_t i = 0; i < n; ++i) { prev_button_[i] = controllers[i].grab_button; }
    return res;
}

} // namespace vrctt::core
