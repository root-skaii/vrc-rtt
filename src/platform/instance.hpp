#pragma once

namespace vrctt::platform::instance {

inline constexpr const wchar_t* k_main_window_class = L"VrcRttMainWindow";
inline constexpr const wchar_t* k_hud_window_class  = L"VrcRttMiniHudWindow";

// Attempts to acquire single-instance lock. If another VRC-RTT is running, activates its window and returns false.
[[nodiscard]] bool acquire_or_activate_existing();
void               release();

} // namespace vrctt::platform::instance
