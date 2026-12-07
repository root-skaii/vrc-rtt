#include "audio/tts_server_mgr.hpp"

#include "core/http_client.hpp"
#include "core/log.hpp"
#include "core/sysinfo.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <thread>

namespace vrctt::audio {

namespace {

std::int64_t steady_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

std::string build_tts_health_url(std::string_view base_url, int provider)
{
    std::string out{core::text::trim(base_url)};
    while (!out.empty() && out.back() == '/') { out.pop_back(); }
    if (out.empty()) {
        return (provider == 2) ? "http://127.0.0.1:50021/version" : "http://127.0.0.1:8880/v1/models";
    }
    if (provider == 2) {
        return out + "/version";
    }
    if (out.ends_with("/audio/speech")) {
        out.resize(out.size() - std::string_view{"/audio/speech"}.size());
    }
    if (out.ends_with("/v1")) {
        return out + "/models";
    }
    return out + "/health";
}

TtsServerManager::~TtsServerManager()
{
    stop();
}

bool TtsServerManager::health_ping(std::string_view url) const
{
    if (url.empty()) { return false; }
    const auto r = core::http_get(url, "VRC-RTT/0.1", 600);
    return r.status_code >= 200 && r.status_code < 400;
}

void TtsServerManager::touch_activity() noexcept
{
    last_used_ms_.store(steady_now_ms(), std::memory_order_release);
}

bool TtsServerManager::unload_if_idle(int idle_minutes)
{
    if (idle_minutes <= 0 || !running_.load(std::memory_order_acquire)) { return false; }
    const std::int64_t last = last_used_ms_.load(std::memory_order_acquire);
    if (last <= 0) { return false; }
    if (steady_now_ms() - last < static_cast<std::int64_t>(idle_minutes) * 60'000LL) { return false; }

    core::log::info("TTS", "External TTS sidecar idle for {} min; stopping to free VRAM for VRChat", idle_minutes);
    stop();
    return true;
}

bool TtsServerManager::ensure_running(const TtsServerLaunchOptions& opts, std::string* err_out)
{
    const std::lock_guard lock{mu_};

    if (proc_ != nullptr) {
        DWORD code = 0;
        if (::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) && code == STILL_ACTIVE) {
            if (active_opts_.executable == opts.executable &&
                active_opts_.args == opts.args &&
                active_opts_.health_url == opts.health_url) {
                touch_activity();
                return true;
            }
        }
        ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
        ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
        ::CloseHandle(static_cast<HANDLE>(proc_));
        proc_ = nullptr;
        running_.store(false, std::memory_order_release);
    }

    // If user already started their own external TTS server, reuse it cleanly without spawning a duplicate.
    if (!opts.health_url.empty() && health_ping(opts.health_url)) {
        touch_activity();
        return true;
    }

    const std::string exe_trimmed{core::text::trim(opts.executable)};
    if (exe_trimmed.empty()) {
        if (err_out) { *err_out = "TTS sidecar executable path is empty"; }
        return false;
    }

    std::error_code ec;
    const std::wstring wexe = core::text::widen(exe_trimmed);
    const std::filesystem::path exe_p{wexe};
    const std::wstring wdir = exe_p.has_parent_path() ? exe_p.parent_path().wstring() : L".";

    std::wstring wcmd = std::format(L"\"{}\"", wexe);
    if (const std::string_view tr_args = core::text::trim(opts.args); !tr_args.empty()) {
        wcmd.push_back(L' ');
        wcmd += core::text::widen(tr_args);
    }

    (void)job_.create();
    STARTUPINFOW si{};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    DWORD create_flags = CREATE_NO_WINDOW;
    if (opts.low_priority) {
        create_flags |= BELOW_NORMAL_PRIORITY_CLASS;
    }

    if (!::CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, FALSE,
                          create_flags, nullptr, wdir.c_str(), &si, &pi)) {
        if (err_out) { *err_out = "Failed to launch TTS server (" + std::to_string(::GetLastError()) + ")"; }
        return false;
    }

    (void)job_.assign_process(pi.hProcess);
    if (opts.reserve_vrchat_cores) {
        const std::uint64_t mask = core::compute_vrc_safe_affinity_mask(std::thread::hardware_concurrency());
        if (mask != 0) {
            (void)::SetProcessAffinityMask(pi.hProcess, static_cast<DWORD_PTR>(mask));
        }
    }
    ::CloseHandle(pi.hThread);
    proc_        = pi.hProcess;
    active_opts_ = opts;
    touch_activity();

    core::log::info("TTS", "Starting external TTS sidecar: {}", exe_trimmed);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while (std::chrono::steady_clock::now() < deadline) {
        DWORD code = 0;
        if (!::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) || code != STILL_ACTIVE) {
            ::CloseHandle(static_cast<HANDLE>(proc_));
            proc_ = nullptr;
            if (err_out) { *err_out = "TTS sidecar exited during startup (code " + std::to_string(code) + ")"; }
            return false;
        }
        if (opts.health_url.empty() || health_ping(opts.health_url)) {
            running_.store(true, std::memory_order_release);
            touch_activity();
            core::log::info("TTS", "External TTS sidecar ready ({})", opts.health_url);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    if (err_out) { *err_out = "Timed out waiting for TTS sidecar health endpoint"; }
    return false;
}

void TtsServerManager::stop()
{
    const std::lock_guard lock{mu_};
    if (proc_ != nullptr) {
        ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
        ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
        ::CloseHandle(static_cast<HANDLE>(proc_));
        proc_ = nullptr;
        running_.store(false, std::memory_order_release);
    }
    job_.close();
    active_opts_ = TtsServerLaunchOptions{};
}

std::string TtsServerManager::active_health_url() const
{
    const std::lock_guard lock{mu_};
    return active_opts_.health_url;
}

} // namespace vrctt::audio
