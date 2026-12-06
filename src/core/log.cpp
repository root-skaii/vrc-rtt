#include "core/log.hpp"

#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <share.h>

#include <cstdio>
#include <filesystem>
#include <mutex>

namespace vrctt::core::log {

namespace {

strata::log_queue     g_queue{16384};
std::mutex            g_file_mu;
std::mutex            g_wake_mu;
std::function<void()> g_waker;
FILE*                 g_file = nullptr;
std::string           g_file_path;
std::size_t           g_file_bytes = 0;
constexpr std::size_t k_max_log_bytes = 10u * 1024u * 1024u;

const char* level_str(strata::log_level lvl) noexcept
{
    switch (lvl) {
    case strata::log_level::trace: return "TRC";
    case strata::log_level::debug: return "DBG";
    case strata::log_level::info:  return "INF";
    case strata::log_level::warn:  return "WRN";
    case strata::log_level::error: return "ERR";
    }
    return "INF";
}

void write_to_file_locked(strata::log_level lvl, std::string_view line)
{
    if (g_file == nullptr) { return; }
    if (g_file_bytes > k_max_log_bytes) {
        std::fclose(g_file);
        g_file = nullptr;
        std::error_code ec;
        const std::wstring cur = text::widen(g_file_path);
        const std::wstring old = text::widen(g_file_path + ".prev");
        std::filesystem::rename(cur, old, ec);
        g_file = _wfsopen(cur.c_str(), L"ab", _SH_DENYWR);
        g_file_bytes = 0;
        if (g_file == nullptr) { return; }
    }
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const std::string clk = strata::log_buffer::clock_text(now_ms);
    const std::string out = std::format("{} [{}] {}\n", clk, level_str(lvl), line);
    std::fwrite(out.data(), 1, out.size(), g_file);
    std::fflush(g_file);
    g_file_bytes += out.size();
}

} // namespace

void set_waker(std::function<void()> waker)
{
    const std::lock_guard lock{g_wake_mu};
    g_waker = std::move(waker);
}

void enable_file(std::string_view path)
{
    const std::lock_guard lock{g_file_mu};
    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    g_file_path = std::string{path};
    const std::filesystem::path p{text::widen(g_file_path)};
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    g_file = _wfsopen(p.c_str(), L"ab", _SH_DENYWR);
    if (g_file != nullptr) {
        std::error_code ec;
        g_file_bytes = static_cast<std::size_t>(std::filesystem::file_size(p, ec));
    }
}

void disable_file()
{
    const std::lock_guard lock{g_file_mu};
    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }
}

bool file_enabled()
{
    const std::lock_guard lock{g_file_mu};
    return g_file != nullptr;
}

std::size_t drain(strata::log_buffer& target)
{
    return g_queue.drain_into(target);
}

void write(strata::log_level level, std::string_view tag, std::string_view msg)
{
    std::string formatted;
    if (tag.empty()) {
        formatted = std::string{msg};
    } else {
        formatted.reserve(tag.size() + msg.size() + 3);
        formatted.push_back('[');
        formatted.append(tag);
        formatted.append("] ");
        formatted.append(msg);
    }

    g_queue.add(level, formatted);

    {
        const std::lock_guard lock{g_file_mu};
        write_to_file_locked(level, formatted);
    }

    std::function<void()> wake;
    {
        const std::lock_guard lock{g_wake_mu};
        wake = g_waker;
    }
    if (wake) { wake(); }
}

std::string format_recent(const strata::log_buffer& buf, std::size_t max_lines)
{
    const std::size_t total = buf.size();
    const std::size_t start = total > max_lines ? total - max_lines : 0;
    std::string       out;
    for (std::size_t i = start; i < total; ++i) {
        const auto& l = buf[i];
        out.append(strata::log_buffer::clock_text(l.wall_ms));
        out.append(" [");
        out.append(level_str(l.level));
        out.append("] ");
        out.append(l.text());
        out.push_back('\n');
    }
    return out;
}

} // namespace vrctt::core::log
