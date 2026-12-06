#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif

#include "osc/vrchat_osc.hpp"

#include "core/log.hpp"
#include "core/text.hpp"
#include "osc/osc_packet.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <vector>

namespace vrctt::osc {

namespace {

struct WsaInit {
    WsaInit() noexcept
    {
        WSADATA wsa{};
        (void)::WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WsaInit() noexcept { ::WSACleanup(); }
};

WsaInit& ensure_wsa() noexcept
{
    static WsaInit inst;
    return inst;
}

} // namespace

std::string format_chatbox_payload(std::string_view target_text,
                                   std::string_view source_text,
                                   core::ChatboxFormat fmt)
{
    const std::string_view tgt = core::text::trim(target_text);
    const std::string_view src = core::text::trim(source_text);
    if (fmt == core::ChatboxFormat::target_only || src.empty()) {
        return std::string{tgt};
    }
    return std::string{tgt} + "\n(" + std::string{src} + ")";
}

VrchatOsc::~VrchatOsc()
{
    stop();
}

void VrchatOsc::configure(std::string host, int send_port, int recv_port, bool enable_recv,
                          std::function<void(bool muted)> on_mute_self,
                          bool                            enable_osc_query)
{
    stop();
    (void)ensure_wsa();

    {
        const std::lock_guard lock{mu_};
        host_             = host.empty() ? "127.0.0.1" : std::move(host);
        send_port_        = send_port;
        recv_port_        = recv_port;
        enable_recv_      = enable_recv;
        enable_osc_query_ = enable_osc_query;
        on_mute_self_     = std::move(on_mute_self);
    }
    active_send_port_.store(send_port, std::memory_order_release);
    active_recv_port_.store(recv_port, std::memory_order_release);

    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    send_sock_ = (s == INVALID_SOCKET) ? ~std::uintptr_t{0} : static_cast<std::uintptr_t>(s);

    stop_req_.store(false, std::memory_order_release);
    send_thread_ = std::jthread{[this] { sender_loop(); }};
    if (enable_recv) {
        recv_thread_ = std::jthread{[this] { receiver_loop(); }};
    } else if (enable_osc_query) {
        osc_query_.start("VRC-RTT", 0, [this](int p) {
            if (p > 0) { active_send_port_.store(p, std::memory_order_release); }
        });
    }
}

void VrchatOsc::stop()
{
    stop_req_.store(true, std::memory_order_release);
    osc_query_.stop();
    cv_.notify_all();

    if (recv_sock_ != ~std::uintptr_t{0}) {
        ::closesocket(static_cast<SOCKET>(recv_sock_));
        recv_sock_ = ~std::uintptr_t{0};
    }
    if (send_thread_.joinable()) { send_thread_.join(); }
    if (recv_thread_.joinable()) { recv_thread_.join(); }

    if (send_sock_ != ~std::uintptr_t{0}) {
        ::closesocket(static_cast<SOCKET>(send_sock_));
        send_sock_ = ~std::uintptr_t{0};
    }
    recv_bound_.store(false, std::memory_order_release);
}

void VrchatOsc::send_chatbox(std::string_view text, bool play_sfx)
{
    auto chunks = core::text::split_chatbox_chunks(text, 144, 3);
    if (chunks.empty()) { return; }

    {
        const std::lock_guard lock{mu_};
        // Keep queue fresh: cap backlog at 4 items so old speech doesn't lag minutes behind.
        while (queue_.size() > 3) { queue_.pop_front(); }
        for (auto& c : chunks) {
            queue_.push_back({std::move(c), play_sfx});
        }
    }
    cv_.notify_one();
}

void VrchatOsc::clear_chatbox()
{
    {
        const std::lock_guard lock{mu_};
        queue_.clear();
    }
    (void)send_raw(encode_chatbox_typing(false));
    (void)send_raw(encode_chatbox_input("", true, false));
}

void VrchatOsc::set_typing(bool typing)
{
    (void)send_raw(encode_chatbox_typing(typing));
}

void VrchatOsc::set_auto_clear_seconds(int seconds)
{
    auto_clear_sec_.store(std::clamp(seconds, 0, 120), std::memory_order_release);
    cv_.notify_one();
}

bool VrchatOsc::send_raw(const std::vector<std::uint8_t>& pkt)
{
    if (send_sock_ == ~std::uintptr_t{0} || pkt.empty()) { return false; }

    std::string host;
    const int   port = active_send_port_.load(std::memory_order_acquire);
    {
        const std::lock_guard lock{mu_};
        host = host_;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = ::htons(static_cast<u_short>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    }

    const int n = ::sendto(static_cast<SOCKET>(send_sock_),
                           reinterpret_cast<const char*>(pkt.data()),
                           static_cast<int>(pkt.size()),
                           0,
                           reinterpret_cast<const sockaddr*>(&addr),
                           sizeof(addr));
    if (n > 0) {
        sent_count_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

void VrchatOsc::sender_loop()
{
    auto last_send = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    bool has_active_text = false;
    constexpr auto min_gap = std::chrono::milliseconds(1550); // VRChat chatbox rate-limit guard

    while (!stop_req_.load(std::memory_order_acquire)) {
        QueuedText next;
        bool       have_next = false;
        {
            std::unique_lock lock{mu_};
            const int clear_s = auto_clear_sec_.load(std::memory_order_acquire);
            if (queue_.empty() && has_active_text && clear_s > 0) {
                const auto deadline = last_send + std::chrono::seconds(clear_s);
                cv_.wait_until(lock, deadline, [&] {
                    return stop_req_.load(std::memory_order_acquire) || !queue_.empty() ||
                           auto_clear_sec_.load(std::memory_order_acquire) != clear_s;
                });
                if (stop_req_.load(std::memory_order_acquire)) { break; }
                if (queue_.empty()) {
                    const int cur_s = auto_clear_sec_.load(std::memory_order_acquire);
                    if (cur_s > 0 && std::chrono::steady_clock::now() >= last_send + std::chrono::seconds(cur_s)) {
                        has_active_text = false;
                        lock.unlock();
                        (void)send_raw(encode_chatbox_input("", true, false));
                        core::log::debug("OSC", "Auto-cleared VRChat chatbox after {}s idle", cur_s);
                    }
                    continue;
                }
            } else {
                cv_.wait(lock, [&] { return stop_req_.load(std::memory_order_acquire) || !queue_.empty(); });
            }
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            if (!queue_.empty()) {
                next      = std::move(queue_.front());
                queue_.pop_front();
                have_next = true;
            }
        }
        if (!have_next) { continue; }

        const auto now = std::chrono::steady_clock::now();
        if (now - last_send < min_gap) {
            const auto wait_for = min_gap - (now - last_send);
            std::unique_lock lock{mu_};
            cv_.wait_for(lock, wait_for, [&] { return stop_req_.load(std::memory_order_acquire); });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
        }

        (void)send_raw(encode_chatbox_typing(false));
        if (send_raw(encode_chatbox_input(next.text, true, next.sfx))) {
            last_send       = std::chrono::steady_clock::now();
            has_active_text = !next.text.empty();
            core::log::debug("OSC", "Sent /chatbox/input ({} bytes)", next.text.size());
        }
    }
}

void VrchatOsc::receiver_loop()
{
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { return; }

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = ::htons(static_cast<u_short>(recv_port_));
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);

    bool dynamic_port = false;
    if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        if (enable_osc_query_) {
            // Port 9001 is likely held by VRCFT / VRCOSC: bind an ephemeral free UDP port and advertise it via OSCQuery!
            addr.sin_port = 0;
            if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
                core::log::warn("OSC", "Could not bind dynamic UDP port for MuteSelf sync");
                ::closesocket(s);
                return;
            }
            dynamic_port = true;
        } else {
            core::log::warn("OSC", "Could not bind UDP :{} for MuteSelf sync (port in use?)", recv_port_);
            ::closesocket(s);
            return;
        }
    }

    int bound_port = recv_port_;
    int alen       = sizeof(addr);
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &alen) == 0) {
        bound_port = static_cast<int>(::ntohs(addr.sin_port));
    }

    recv_sock_ = static_cast<std::uintptr_t>(s);
    active_recv_port_.store(bound_port, std::memory_order_release);
    recv_bound_.store(true, std::memory_order_release);
    core::log::info("OSC", "Listening on 127.0.0.1:{} for VRChat MuteSelf{}",
                    bound_port, dynamic_port ? " (dynamic OSCQuery port)" : "");

    if (enable_osc_query_) {
        osc_query_.start("VRC-RTT", bound_port, [this](int p) {
            if (p > 0) { active_send_port_.store(p, std::memory_order_release); }
        });
    }

    std::uint8_t            buf[4096]{};
    std::vector<OscMessage> msgs;
    while (!stop_req_.load(std::memory_order_acquire)) {
        const int n = ::recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0, nullptr, nullptr);
        if (n <= 0) { break; }
        msgs.clear();
        if (!decode_packet({buf, static_cast<std::size_t>(n)}, msgs)) { continue; }
        for (const auto& m : msgs) {
            if (m.address == "/avatar/parameters/MuteSelf" && !m.args.empty()) {
                bool muted = false;
                if (std::holds_alternative<bool>(m.args[0])) {
                    muted = std::get<bool>(m.args[0]);
                } else if (std::holds_alternative<std::int32_t>(m.args[0])) {
                    muted = std::get<std::int32_t>(m.args[0]) != 0;
                } else if (std::holds_alternative<float>(m.args[0])) {
                    muted = std::get<float>(m.args[0]) >= 0.5f;
                }
                std::function<void(bool)> cb;
                {
                    const std::lock_guard lock{mu_};
                    cb = on_mute_self_;
                }
                if (cb) { cb(muted); }
            }
        }
    }
}

} // namespace vrctt::osc
