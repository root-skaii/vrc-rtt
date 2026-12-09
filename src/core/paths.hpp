#pragma once

#include <string>
#include <string_view>

namespace vrctt::core::paths {

// Directory containing the running executable (UTF-8, no trailing slash).
[[nodiscard]] std::string exe_dir();
// Current working directory (UTF-8, no trailing slash).
[[nodiscard]] std::string cwd();

// True if portable mode is active (`vrc-rtt.ini` or `.env` exists next to the exe).
[[nodiscard]] bool is_portable();

// Per-user config/data root (%APPDATA%\VRC-RTT or exe_dir when portable).
[[nodiscard]] std::string config_dir();
// Large model/runtime cache root (%LOCALAPPDATA%\VRC-RTT\models or <exe_dir>\models).
[[nodiscard]] std::string models_dir();
[[nodiscard]] std::string llama_runtime_dir();
[[nodiscard]] std::string sherpa_runtime_dir();
[[nodiscard]] std::string logs_dir();
[[nodiscard]] std::string sessions_dir();
// Local-only audio research recordings (%LOCALAPPDATA%\VRC-RTT\recordings or <exe_dir>\recordings).
[[nodiscard]] std::string recordings_dir();

[[nodiscard]] std::string settings_file();
[[nodiscard]] std::string ui_state_file();
[[nodiscard]] std::string glossary_file();
[[nodiscard]] std::string log_file();

// Searches exe_dir/.env, cwd/.env, then config_dir/.env. Returns the first existing path, or cwd/.env.
[[nodiscard]] std::string resolve_env_file();

// Ensures a directory tree exists (UTF-8 path).
bool ensure_dir(std::string_view dir);

[[nodiscard]] std::string join(std::string_view a, std::string_view b);

} // namespace vrctt::core::paths
