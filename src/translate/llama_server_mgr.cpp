#include "translate/llama_server_mgr.hpp"

#include "core/http_client.hpp"
#include "core/log.hpp"
#include "core/sysinfo.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <thread>

namespace vrctt::translate {

namespace {

std::int64_t steady_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

std::string build_llama_server_args(std::string_view          gguf_path,
                                    const LlamaLaunchOptions& opts,
                                    bool                      safe_fallback)
{
    const int         ngl     = opts.use_gpu ? std::clamp(opts.gpu_layers, 0, 99) : 0;
    const int         threads = std::clamp(opts.cpu_threads, 1, 16);
    const int         ctx     = std::clamp(opts.context_size, 512, 4096);
    const std::string gguf_lo = core::text::to_lower_ascii(gguf_path);
    const bool        plamo3  = gguf_lo.find("plamo-3-translate") != std::string::npos;

    std::string args = std::format(
        "-m \"{}\" --host 127.0.0.1 --port {} -ngl {} -t {} -c {} --cache-reuse 32 --no-webui",
        gguf_path, opts.port, ngl, threads, ctx);

    if (!safe_fallback) {
        // Always enable Flash Attention (-fa on) regardless of profile, cap host prompt-cache RAM to 64 MiB
        // (llama-server defaults to 8192 MiB!), and run 2 unified-KV slots (-np 2 --kv-unified -sps 0.5) so
        // Outgoing (My->Target) and Incoming (Target->My) system prefixes stay simultaneously warm without evicting each other.
        args += " -fa on -np 2 --kv-unified -sps 0.5 --cache-ram 64";
        if (opts.low_priority) {
            args += " --poll 0";
        }
        if (opts.low_lag_microbatch) {
            // Keep FP16 KV cache (empirically 1.4-1.9x faster startup, avoids 10s+ Vulkan q8_0 KV stalls on HY-MT3,
            // and preserves glossary fidelity); bound microbatches so VRChat frames never stall.
            args += " -b 256 -ub 128";
        } else {
            args += " -b 512 -ub 256";
        }
        if (!plamo3) {
            args += " --reasoning-budget 0 --reasoning-format none --jinja";
        }
        if (opts.use_gpu && opts.gpu_device >= 0) {
            args += std::format(" --main-gpu {}", opts.gpu_device);
        }
    }
    if (plamo3) {
        args += " --jinja --no-prefill-assistant";
    }
    return args;
}

LlamaServerManager::~LlamaServerManager()
{
    stop();
}

bool LlamaServerManager::health_ping(int port)
{
    const auto r = core::http_get(std::format("http://127.0.0.1:{}/health", port), "VRC-RTT/0.1", 600);
    return r.status_code == 200;
}

void LlamaServerManager::touch_activity() noexcept
{
    last_used_ms_.store(steady_now_ms(), std::memory_order_release);
}

bool LlamaServerManager::unload_if_idle(int idle_minutes)
{
    if (idle_minutes <= 0 || !running_.load(std::memory_order_acquire)) { return false; }
    const std::int64_t last = last_used_ms_.load(std::memory_order_acquire);
    if (last <= 0) { return false; }
    const std::int64_t elapsed_ms = steady_now_ms() - last;
    if (elapsed_ms < static_cast<std::int64_t>(idle_minutes) * 60'000LL) { return false; }

    core::log::info("LLM", "Local llama-server idle for {} min; stopping to free VRAM/RAM for VRChat", idle_minutes);
    stop();
    return true;
}

bool LlamaServerManager::launch_once_locked(std::string_view          exe_path,
                                            std::string_view          gguf_path,
                                            const LlamaLaunchOptions& opts,
                                            bool                      safe_fallback,
                                            std::string*              err_out)
{
    (void)job_.create();

    const std::wstring wexe = core::text::widen(exe_path);
    const std::wstring wdir = std::filesystem::path{wexe}.parent_path().wstring();
    const std::string  args = build_llama_server_args(gguf_path, opts, safe_fallback);
    std::wstring       wcmd = std::format(L"\"{}\" {}", wexe, core::text::widen(args));

    STARTUPINFOW si{};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    DWORD create_flags = CREATE_NO_WINDOW;
    if (opts.low_priority) {
        create_flags |= BELOW_NORMAL_PRIORITY_CLASS;
    }

    if (!::CreateProcessW(wexe.c_str(), wcmd.data(), nullptr, nullptr, FALSE,
                          create_flags, nullptr, wdir.c_str(), &si, &pi)) {
        if (err_out) { *err_out = "Failed to launch llama-server.exe (" + std::to_string(::GetLastError()) + ")"; }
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
    model_path_  = std::string{gguf_path};
    touch_activity();

    core::log::info("LLM", "Starting llama-server on port {} (ngl={}, t={}, ctx={}, low_prio={}, fallback={})...",
                    opts.port, opts.use_gpu ? opts.gpu_layers : 0, opts.cpu_threads, opts.context_size,
                    opts.low_priority ? "yes" : "no", safe_fallback ? "yes" : "no");

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while (std::chrono::steady_clock::now() < deadline) {
        DWORD code = 0;
        if (!::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) || code != STILL_ACTIVE) {
            ::CloseHandle(static_cast<HANDLE>(proc_));
            proc_ = nullptr;
            if (err_out) { *err_out = "llama-server exited during model load (code " + std::to_string(code) + ")"; }
            return false;
        }
        if (health_ping(opts.port)) {
            running_.store(true, std::memory_order_release);
            touch_activity();
            core::log::info("LLM", "llama-server ready on 127.0.0.1:{}", opts.port);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }

    if (err_out) { *err_out = "Timed out waiting for llama-server health check"; }
    return false;
}

bool LlamaServerManager::ensure_running(std::string_view          exe_path,
                                        std::string_view          gguf_path,
                                        const LlamaLaunchOptions& opts,
                                        std::string*              err_out)
{
    const std::lock_guard lock{mu_};

    if (proc_ != nullptr) {
        DWORD code = 0;
        if (::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) && code == STILL_ACTIVE) {
            if (model_path_ == gguf_path &&
                active_opts_.port == opts.port &&
                active_opts_.use_gpu == opts.use_gpu &&
                active_opts_.gpu_layers == opts.gpu_layers &&
                active_opts_.gpu_device == opts.gpu_device &&
                active_opts_.cpu_threads == opts.cpu_threads &&
                active_opts_.context_size == opts.context_size &&
                active_opts_.low_priority == opts.low_priority &&
                active_opts_.low_lag_microbatch == opts.low_lag_microbatch &&
                health_ping(active_opts_.port)) {
                touch_activity();
                return true;
            }
        }
        // Stop stale instance if model/options changed or process died.
        ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
        ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
        ::CloseHandle(static_cast<HANDLE>(proc_));
        proc_ = nullptr;
        running_.store(false, std::memory_order_release);
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(core::text::widen(exe_path), ec)) {
        if (err_out) { *err_out = "Local LLM runtime (llama-server.exe) is not installed"; }
        return false;
    }
    if (!std::filesystem::is_regular_file(core::text::widen(gguf_path), ec)) {
        if (err_out) { *err_out = "Selected local GGUF model is not downloaded"; }
        return false;
    }

    std::string first_err;
    if (launch_once_locked(exe_path, gguf_path, opts, false, &first_err)) {
        return true;
    }

    // Automatic zero-regression retry: if an older llama-server.exe rejected new optimization flags
    // (like --poll 0, -fa on, or -ctk q8_0), fall back once to safe baseline flags.
    core::log::warn("LLM", "Optimized llama-server launch failed ({}); retrying with safe baseline flags", first_err);
    if (launch_once_locked(exe_path, gguf_path, opts, true, err_out)) {
        return true;
    }
    if (err_out && err_out->empty()) { *err_out = first_err; }
    return false;
}

void LlamaServerManager::stop()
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
    model_path_.clear();
}

bool LlamaServerManager::is_running()
{
    return running_.load(std::memory_order_acquire);
}

std::string LlamaServerManager::endpoint_url() const
{
    const std::lock_guard lock{mu_};
    return std::format("http://127.0.0.1:{}/v1", active_opts_.port);
}

std::string LlamaServerManager::loaded_model_path() const
{
    const std::lock_guard lock{mu_};
    return model_path_;
}

} // namespace vrctt::translate
