#pragma once

#include "strata/log.hpp"
#include "strata/log_queue.hpp"

#include <chrono>
#include <format>
#include <functional>
#include <string>
#include <string_view>

namespace vrctt::core::log {

// Sets an optional UI wake callback triggered whenever a log message is queued.
void set_waker(std::function<void()> waker);

// File logging toggle (writes timestamped lines to `path`, rotating when > 10 MB).
void enable_file(std::string_view path);
void disable_file();
[[nodiscard]] bool file_enabled();

// Drains pending background logs into the UI's `strata::log_buffer`.
std::size_t drain(strata::log_buffer& target);

void write(strata::log_level level, std::string_view tag, std::string_view msg);

template <class... Args>
inline void trace(std::string_view tag, std::format_string<Args...> fmt, Args&&... args)
{
    write(strata::log_level::trace, tag, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
inline void debug(std::string_view tag, std::format_string<Args...> fmt, Args&&... args)
{
    write(strata::log_level::debug, tag, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
inline void info(std::string_view tag, std::format_string<Args...> fmt, Args&&... args)
{
    write(strata::log_level::info, tag, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
inline void warn(std::string_view tag, std::format_string<Args...> fmt, Args&&... args)
{
    write(strata::log_level::warn, tag, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
inline void error(std::string_view tag, std::format_string<Args...> fmt, Args&&... args)
{
    write(strata::log_level::error, tag, std::format(fmt, std::forward<Args>(args)...));
}

// Exports recent lines from a log_buffer as UTF-8 text.
[[nodiscard]] std::string format_recent(const strata::log_buffer& buf, std::size_t max_lines = 400);

} // namespace vrctt::core::log
