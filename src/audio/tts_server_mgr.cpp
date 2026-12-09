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
    } else if (out.ends_with("/v1/tts")) {
        out.resize(out.size() - std::string_view{"/tts"}.size());
        return out + "/health";
    } else if (out.ends_with("/tts")) {
        out.resize(out.size() - std::string_view{"/tts"}.size());
        return out + "/openapi.json";
    }
    if (out.ends_with("/v1")) {
        return out + "/models";
    }
    return out + "/health";
}

std::string extract_url_origin(std::string_view url)
{
    std::string s = core::text::to_lower_ascii(core::text::trim(url));
    const std::size_t sep = s.find("://");
    if (sep == std::string::npos || sep == 0) { return {}; }
    const std::size_t auth_start = sep + 3;
    const std::size_t path_pos   = s.find_first_of("/?#", auth_start);
    std::string       authority  = (path_pos == std::string::npos)
        ? s.substr(auth_start)
        : s.substr(auth_start, path_pos - auth_start);
    if (authority.empty()) { return {}; }
    if (authority == "localhost") {
        authority = "127.0.0.1";
    } else if (authority.starts_with("localhost:")) {
        authority = "127.0.0.1" + authority.substr(std::string_view{"localhost"}.size());
    }
    return s.substr(0, auth_start) + authority;
}

bool tts_sidecar_matches_endpoint(std::string_view health_url, std::string_view endpoint_url)
{
    const std::string a = extract_url_origin(health_url);
    const std::string b = extract_url_origin(endpoint_url);
    return !a.empty() && a == b;
}

std::string infer_sidecar_working_dir(std::string_view exe_path)
{
    const std::string trimmed{core::text::trim(exe_path)};
    if (trimmed.empty()) { return "."; }
    const std::filesystem::path exe_p{core::text::widen(trimmed)};
    const std::filesystem::path parent = exe_p.has_parent_path() ? exe_p.parent_path() : std::filesystem::path{L"."};
    const std::string fname_lo = core::text::to_lower_ascii(core::text::narrow(exe_p.filename().wstring()));
    if (fname_lo == "python.exe" || fname_lo == "pythonw.exe") {
        const std::string p1 = core::text::to_lower_ascii(core::text::narrow(parent.filename().wstring()));
        if (p1 == "runtime" && parent.has_parent_path()) {
            return core::text::narrow(parent.parent_path().wstring());
        }
        if (p1 == "scripts" && parent.has_parent_path()) {
            const auto gp = parent.parent_path();
            const std::string p2 = core::text::to_lower_ascii(core::text::narrow(gp.filename().wstring()));
            if ((p2 == ".venv" || p2 == "venv" || p2 == "env") && gp.has_parent_path()) {
                return core::text::narrow(gp.parent_path().wstring());
            }
        }
    }
    return core::text::narrow(parent.wstring());
}

TtsServerManager::~TtsServerManager()
{
    stop();
}

void TtsServerManager::set_on_update(std::function<void()> cb)
{
    const std::lock_guard lock{meta_mu_};
    on_update_ = std::move(cb);
}

void TtsServerManager::set_status(std::string text)
{
    std::function<void()> cb;
    {
        const std::lock_guard lock{meta_mu_};
        if (status_text_ == text) { return; }
        status_text_ = std::move(text);
        cb           = on_update_;
    }
    if (cb) { cb(); }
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
    abort_start_.store(false, std::memory_order_release);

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
        {
            const std::lock_guard mlock{meta_mu_};
            cached_health_url_.clear();
        }
        set_status("Stopping previous sidecar...");
    }

    // If user already started their own external TTS server, reuse it cleanly without spawning a duplicate.
    if (!opts.health_url.empty() && health_ping(opts.health_url)) {
        touch_activity();
        const std::string origin = extract_url_origin(opts.health_url);
        set_status(origin.empty() ? "External server ready" : std::format("External server ready · {}", origin));
        return true;
    }

    const std::string exe_trimmed{core::text::trim(opts.executable)};
    if (exe_trimmed.empty()) {
        set_status("Not configured (executable path is empty)");
        if (err_out) { *err_out = "TTS sidecar executable path is empty"; }
        return false;
    }

    const std::wstring wexe = core::text::widen(exe_trimmed);
    const std::wstring wdir = core::text::widen(infer_sidecar_working_dir(exe_trimmed));

    std::wstring wcmd = std::format(L"\"{}\"", wexe);
    if (const std::string_view tr_args = core::text::trim(opts.args); !tr_args.empty()) {
        wcmd.push_back(L' ');
        wcmd += core::text::widen(tr_args);
    }

    const std::string origin_lbl = extract_url_origin(opts.health_url);
    starting_.store(true, std::memory_order_release);
    set_status(origin_lbl.empty() ? "Starting sidecar..." : std::format("Starting sidecar ({})...", origin_lbl));
    struct StartingGuard {
        std::atomic<bool>& flag;
        ~StartingGuard() { flag.store(false, std::memory_order_release); }
    } starting_guard{starting_};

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
        const std::string e = "Failed to launch TTS server (Win32 " + std::to_string(::GetLastError()) + ")";
        set_status("Error: " + e);
        if (err_out) { *err_out = e; }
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
    {
        const std::lock_guard mlock{meta_mu_};
        cached_health_url_ = opts.health_url;
    }
    touch_activity();

    core::log::info("TTS", "Starting external TTS sidecar: {}", exe_trimmed);

    const auto start_tp = std::chrono::steady_clock::now();
    const auto deadline = start_tp + std::chrono::seconds(120);
    int        last_sec = -1;
    while (std::chrono::steady_clock::now() < deadline) {
        if (abort_start_.load(std::memory_order_acquire)) {
            ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
            ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
            ::CloseHandle(static_cast<HANDLE>(proc_));
            proc_ = nullptr;
            running_.store(false, std::memory_order_release);
            {
                const std::lock_guard mlock{meta_mu_};
                cached_health_url_.clear();
            }
            set_status("Standby");
            if (err_out) { *err_out = "TTS sidecar startup cancelled"; }
            return false;
        }
        DWORD code = 0;
        if (!::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) || code != STILL_ACTIVE) {
            ::CloseHandle(static_cast<HANDLE>(proc_));
            proc_ = nullptr;
            {
                const std::lock_guard mlock{meta_mu_};
                cached_health_url_.clear();
            }
            const std::string e = "TTS sidecar exited during startup (code " + std::to_string(code) + ")";
            set_status("Error: " + e);
            if (err_out) { *err_out = e; }
            return false;
        }
        if (opts.health_url.empty() || health_ping(opts.health_url)) {
            running_.store(true, std::memory_order_release);
            touch_activity();
            set_status(origin_lbl.empty() ? "Running" : std::format("Running · {}", origin_lbl));
            core::log::info("TTS", "External TTS sidecar ready ({})", opts.health_url);
            return true;
        }
        const int sec = static_cast<int>(
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start_tp).count());
        if (sec != last_sec) {
            last_sec = sec;
            set_status(origin_lbl.empty()
                           ? std::format("Starting sidecar ({}s)...", sec)
                           : std::format("Starting sidecar {} ({}s)...", origin_lbl, sec));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
    ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
    ::CloseHandle(static_cast<HANDLE>(proc_));
    proc_ = nullptr;
    running_.store(false, std::memory_order_release);
    {
        const std::lock_guard mlock{meta_mu_};
        cached_health_url_.clear();
    }
    set_status("Error: Timed out waiting 120s for sidecar startup");
    if (err_out) { *err_out = "Timed out waiting 120s for TTS sidecar health endpoint"; }
    return false;
}

void TtsServerManager::stop()
{
    abort_start_.store(true, std::memory_order_release);
    running_.store(false, std::memory_order_release);
    {
        const std::lock_guard mlock{meta_mu_};
        cached_health_url_.clear();
    }
    const std::lock_guard lock{mu_};
    if (proc_ != nullptr) {
        ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
        ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
        ::CloseHandle(static_cast<HANDLE>(proc_));
        proc_ = nullptr;
    }
    job_.close();
    active_opts_ = TtsServerLaunchOptions{};
    set_status("Standby");
}

void TtsServerManager::stop_if_matching(std::string_view expected_health_url)
{
    if (expected_health_url.empty()) { return; }
    {
        const std::lock_guard mlock{meta_mu_};
        if (!tts_sidecar_matches_endpoint(cached_health_url_, expected_health_url)) {
            return;
        }
    }
    const std::lock_guard lock{mu_};
    if (proc_ == nullptr || !tts_sidecar_matches_endpoint(active_opts_.health_url, expected_health_url)) {
        return;
    }
    running_.store(false, std::memory_order_release);
    ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
    ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
    ::CloseHandle(static_cast<HANDLE>(proc_));
    proc_ = nullptr;
    job_.close();
    active_opts_ = TtsServerLaunchOptions{};
    {
        const std::lock_guard mlock{meta_mu_};
        cached_health_url_.clear();
    }
    set_status("Standby");
}

std::string TtsServerManager::active_health_url() const
{
    const std::lock_guard lock{meta_mu_};
    return cached_health_url_;
}

std::string TtsServerManager::status_text() const
{
    const std::lock_guard lock{meta_mu_};
    return status_text_;
}

} // namespace vrctt::audio
