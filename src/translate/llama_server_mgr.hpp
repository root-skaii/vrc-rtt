#pragma once

#include "platform/job_object.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace vrctt::translate {

struct LlamaLaunchOptions {
    int  port{18791};
    bool use_gpu{true};
    int  gpu_layers{99};
    int  gpu_device{-1};          // -1 = auto default GPU, >= 0 = explicit device index
    int  cpu_threads{4};
    int  context_size{1024};      // 1024 (low VRAM) .. 2048
    bool low_priority{true};      // BELOW_NORMAL_PRIORITY_CLASS + --poll 0
    bool reserve_vrchat_cores{true};
    bool low_lag_microbatch{true}; // -ctk q8_0 -ctv q8_0 -b 256 -ub 128 (vs -b 512 -ub 256 in Max Speed)
};

// Pure testable builder for `llama-server.exe` command-line arguments.
[[nodiscard]] std::string build_llama_server_args(std::string_view          gguf_path,
                                                  const LlamaLaunchOptions& opts,
                                                  bool                      safe_fallback = false);

class LlamaServerManager {
public:
    LlamaServerManager() = default;
    ~LlamaServerManager();
    LlamaServerManager(const LlamaServerManager&)            = delete;
    LlamaServerManager& operator=(const LlamaServerManager&) = delete;

    // Ensures `llama-server.exe` is running with the specified GGUF model and performance options.
    bool ensure_running(std::string_view          exe_path,
                        std::string_view          gguf_path,
                        const LlamaLaunchOptions& opts,
                        std::string*              err_out = nullptr);

    void stop();
    void touch_activity() noexcept;
    // Stops an idle `llama-server.exe` after `idle_minutes` of inactivity to return VRAM to VRChat.
    // Returns true if an idle server was unloaded.
    bool unload_if_idle(int idle_minutes);

    [[nodiscard]] bool        is_running();
    [[nodiscard]] std::string endpoint_url() const;
    [[nodiscard]] std::string loaded_model_path() const;

private:
    bool health_ping(int port);
    bool launch_once_locked(std::string_view          exe_path,
                            std::string_view          gguf_path,
                            const LlamaLaunchOptions& opts,
                            bool                      safe_fallback,
                            std::string*              err_out);

    mutable std::mutex        mu_;
    platform::JobObject       job_;
    void*                     proc_{nullptr};
    std::atomic<bool>         running_{false};
    std::atomic<std::int64_t> last_used_ms_{0};
    LlamaLaunchOptions        active_opts_{};
    std::string               model_path_;
};

} // namespace vrctt::translate
