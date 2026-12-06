#pragma once

#include "core/settings.hpp"
#include "osc/osc_query.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace vrctt::osc {

// Formats outgoing chatbox text cleanly respecting target_only / bilingual and VRChat's 144-char limit.
[[nodiscard]] std::string format_chatbox_payload(std::string_view target_text,
                                                   std::string_view source_text,
                                                   core::ChatboxFormat fmt);

class VrchatOsc {
public:
    VrchatOsc() = default;
    ~VrchatOsc();
    VrchatOsc(const VrchatOsc&)            = delete;
    VrchatOsc& operator=(const VrchatOsc&) = delete;

    void configure(std::string host, int send_port, int recv_port, bool enable_recv,
                   std::function<void(bool muted)> on_mute_self = {},
                   bool                            enable_osc_query = true);
    void stop();

    // Queues translated text (auto-splits >144 chars into paginated chunks and paces at >=1.55s).
    void send_chatbox(std::string_view text, bool play_sfx);
    void clear_chatbox();
    void set_typing(bool typing);
    void set_auto_clear_seconds(int seconds);

    [[nodiscard]] bool           receiver_bound() const noexcept { return recv_bound_.load(std::memory_order_acquire); }
    [[nodiscard]] int            active_send_port() const noexcept { return active_send_port_.load(std::memory_order_acquire); }
    [[nodiscard]] int            active_recv_port() const noexcept { return active_recv_port_.load(std::memory_order_acquire); }
    [[nodiscard]] OscQueryStatus osc_query_status() const { return osc_query_.status(); }
    [[nodiscard]] std::uint64_t  packets_sent() const noexcept { return sent_count_.load(std::memory_order_relaxed); }

private:
    void sender_loop();
    void receiver_loop();
    bool send_raw(const std::vector<std::uint8_t>& pkt);

    struct QueuedText {
        std::string text;
        bool        sfx{};
    };

    std::mutex              mu_;
    std::condition_variable cv_;
    std::deque<QueuedText>  queue_;
    std::string             host_{"127.0.0.1"};
    int                     send_port_{9000};
    int                     recv_port_{9001};
    bool                    enable_recv_{true};
    bool                    enable_osc_query_{true};
    std::function<void(bool)> on_mute_self_;

    std::atomic<bool>          stop_req_{false};
    std::atomic<bool>          recv_bound_{false};
    std::atomic<int>           active_send_port_{9000};
    std::atomic<int>           active_recv_port_{9001};
    std::atomic<int>           auto_clear_sec_{0};
    std::atomic<std::uint64_t> sent_count_{0};

    OscQueryService osc_query_;
    std::uintptr_t  send_sock_{~std::uintptr_t{0}};
    std::uintptr_t recv_sock_{~std::uintptr_t{0}};
    std::jthread   send_thread_;
    std::jthread   recv_thread_;
};

} // namespace vrctt::osc
