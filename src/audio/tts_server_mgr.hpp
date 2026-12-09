#pragma once

#include "platform/job_object.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace vrctt::audio {

struct TtsServerLaunchOptions {
    std::string executable;
    std::string args;
    std::string health_url;
    bool        low_priority{true};
    bool        reserve_vrchat_cores{true};
};

// Pure testable builder deriving a default health check URL from a TTS server endpoint.
[[nodiscard]] std::string build_tts_health_url(std::string_view base_url, int provider);

// Extracts normalized "scheme://host[:port]" (treating localhost as 127.0.0.1), or empty if invalid.
[[nodiscard]] std::string extract_url_origin(std::string_view url);

// Returns true iff `health_url` and `endpoint_url` refer to the same server origin (scheme + host + port).
[[nodiscard]] bool tts_sidecar_matches_endpoint(std::string_view health_url, std::string_view endpoint_url);

// Derives the best working directory for a sidecar executable (e.g. parent of runtime\python.exe or .venv\Scripts\python.exe).
[[nodiscard]] std::string infer_sidecar_working_dir(std::string_view exe_path);

// Manages an optional local GPU TTS sidecar process (e.g. Qwen3-TTS, Kokoro-FastAPI, Irodori-TTS-Server, VOICEVOX).
class TtsServerManager {
public:
    TtsServerManager() = default;
    ~TtsServerManager();
    TtsServerManager(const TtsServerManager&)            = delete;
    TtsServerManager& operator=(const TtsServerManager&) = delete;

    void set_on_update(std::function<void()> cb);

    // Ensures the configured external TTS server is reachable, launching it if needed.
    bool ensure_running(const TtsServerLaunchOptions& opts, std::string* err_out = nullptr);
    void stop();
    // Stops only if the currently tracked sidecar's origin matches `expected_health_url` (prevents swap races).
    void stop_if_matching(std::string_view expected_health_url);
    void touch_activity() noexcept;
    bool unload_if_idle(int idle_minutes);

    [[nodiscard]] bool        is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool        is_starting() const noexcept { return starting_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string active_health_url() const;
    [[nodiscard]] std::string status_text() const;

private:
    bool health_ping(std::string_view url) const;
    void set_status(std::string text);

    mutable std::mutex        mu_;
    mutable std::mutex        meta_mu_;
    platform::JobObject       job_;
    void*                     proc_{nullptr};
    std::atomic<bool>         running_{false};
    std::atomic<bool>         starting_{false};
    std::atomic<bool>         abort_start_{false};
    std::atomic<std::int64_t> last_used_ms_{0};
    TtsServerLaunchOptions    active_opts_{};
    std::string               cached_health_url_;
    std::string               status_text_{"Standby"};
    std::function<void()>     on_update_;
};

} // namespace vrctt::audio
