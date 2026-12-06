#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vrctt::osc {

// Builds the standard VRChat OSCQuery `GET /?HOST_INFO` JSON payload.
[[nodiscard]] std::string build_oscquery_host_info_json(std::string_view service_name,
                                                        std::string_view osc_ip,
                                                        int              osc_udp_port);

// Builds the root OSCQuery node tree exposing `/avatar/parameters/MuteSelf` (write-only to receive VRChat updates).
[[nodiscard]] std::string build_oscquery_root_json();

// Builds an RFC 6762/6763 mDNS PTR+SRV+TXT+A response advertising `<service_name>.<service_type>` on `127.0.0.1:port`.
[[nodiscard]] std::vector<std::uint8_t> build_mdns_service_announcement(std::string_view service_name,
                                                                        std::string_view service_type,
                                                                        int              port,
                                                                        std::uint32_t    ttl_sec = 120);

// Builds a standard mDNS PTR query packet for `<service_type>` (e.g. `_osc._udp.local.`).
[[nodiscard]] std::vector<std::uint8_t> build_mdns_ptr_query(std::string_view service_type);

// Parses an mDNS packet looking for a `VRChat-Client-*._osc._udp.local.` SRV record.
// Returns the discovered UDP port (>0) if found, or 0 otherwise.
[[nodiscard]] int parse_mdns_vrchat_osc_port(std::span<const std::uint8_t> packet);

struct OscQueryStatus {
    bool        running{};
    int         http_port{};
    int         advertised_osc_recv_port{};
    int         discovered_vrchat_send_port{};
    std::string summary;
};

// Lightweight zero-dependency VRChat OSCQuery server + mDNS advertiser/discoverer.
// Lets VRC-RTT coexist cleanly with VRCFT, VRCOSC, and other OSC apps on dynamic ports.
class OscQueryService {
public:
    OscQueryService() = default;
    ~OscQueryService();
    OscQueryService(const OscQueryService&)            = delete;
    OscQueryService& operator=(const OscQueryService&) = delete;

    // Starts the localhost OSCQuery HTTP server + mDNS advertiser/listener for `osc_recv_port`.
    // Fires `on_vrchat_port_found(port)` whenever a VRChat-Client OSC UDP port is discovered via mDNS.
    void start(std::string service_name,
               int         osc_recv_port,
               std::function<void(int vrchat_send_port)> on_vrchat_port_found = {});
    void stop();

    [[nodiscard]] OscQueryStatus status() const;

private:
    void http_loop();
    void mdns_loop();
    void send_mdns_announce(std::uintptr_t sock, std::uint32_t ttl_sec);

    std::string                               service_name_{"VRC-RTT"};
    std::function<void(int)>                  on_vrchat_port_;
    std::atomic<bool>                         stop_req_{false};
    std::atomic<bool>                         running_{false};
    std::atomic<int>                          http_port_{0};
    std::atomic<int>                          osc_recv_port_{0};
    std::atomic<int>                          discovered_send_port_{0};

    std::uintptr_t                            http_sock_{~std::uintptr_t{0}};
    std::uintptr_t                            mdns_sock_{~std::uintptr_t{0}};
    std::jthread                              http_thread_;
    std::jthread                              mdns_thread_;
    mutable std::mutex                        mu_;
};

} // namespace vrctt::osc
