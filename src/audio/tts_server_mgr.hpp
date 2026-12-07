#pragma once

#include "platform/job_object.hpp"

#include <atomic>
#include <cstdint>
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

// Manages an optional local GPU TTS sidecar process (e.g. Qwen3-TTS, Kokoro-FastAPI, Irodori-TTS-Server, VOICEVOX).
class TtsServerManager {
public:
    TtsServerManager() = default;
    ~TtsServerManager();
    TtsServerManager(const TtsServerManager&)            = delete;
    TtsServerManager& operator=(const TtsServerManager&) = delete;

    // Ensures the configured external TTS server is reachable, launching it if needed.
    bool ensure_running(const TtsServerLaunchOptions& opts, std::string* err_out = nullptr);
    void stop();
    void touch_activity() noexcept;
    bool unload_if_idle(int idle_minutes);

    [[nodiscard]] bool        is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string active_health_url() const;

private:
    bool health_ping(std::string_view url) const;

    mutable std::mutex        mu_;
    platform::JobObject       job_;
    void*                     proc_{nullptr};
    std::atomic<bool>         running_{false};
    std::atomic<std::int64_t> last_used_ms_{0};
    TtsServerLaunchOptions    active_opts_{};
};

} // namespace vrctt::audio
