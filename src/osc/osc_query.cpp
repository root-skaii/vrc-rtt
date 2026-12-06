#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif

#include "osc/osc_query.hpp"

#include "core/json.hpp"
#include "core/log.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>

namespace vrctt::osc {

namespace {

constexpr std::uint16_t k_mdns_port     = 5353;
constexpr const char*   k_mdns_addr     = "224.0.0.251";
constexpr std::uint16_t k_dns_type_a    = 1;
constexpr std::uint16_t k_dns_type_ptr  = 12;
constexpr std::uint16_t k_dns_type_txt  = 16;
constexpr std::uint16_t k_dns_type_srv  = 33;
constexpr std::uint16_t k_dns_class_in  = 1;

void push_u16(std::vector<std::uint8_t>& out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void push_u32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

std::uint16_t read_u16(std::span<const std::uint8_t> buf, std::size_t off) noexcept
{
    if (off + 2 > buf.size()) { return 0; }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(buf[off]) << 8) | buf[off + 1]);
}

void push_dns_name(std::vector<std::uint8_t>& out, std::string_view dotted)
{
    std::size_t i = 0;
    while (i < dotted.size()) {
        std::size_t dot = dotted.find('.', i);
        if (dot == std::string_view::npos) { dot = dotted.size(); }
        const std::size_t len = dot - i;
        if (len > 0 && len <= 63) {
            out.push_back(static_cast<std::uint8_t>(len));
            for (std::size_t k = 0; k < len; ++k) {
                out.push_back(static_cast<std::uint8_t>(dotted[i + k]));
            }
        }
        i = dot + 1;
    }
    out.push_back(0);
}

bool read_dns_name(std::span<const std::uint8_t> pkt, std::size_t& off, std::string& out_name)
{
    out_name.clear();
    std::size_t cur    = off;
    bool        jumped = false;
    int         guard  = 0;

    while (cur < pkt.size() && guard++ < 64) {
        const std::uint8_t len = pkt[cur];
        if (len == 0) {
            if (!jumped) { off = cur + 1; }
            return true;
        }
        if ((len & 0xC0u) == 0xC0u) {
            if (cur + 1 >= pkt.size()) { return false; }
            const std::size_t ptr = (static_cast<std::size_t>(len & 0x3Fu) << 8) | pkt[cur + 1];
            if (ptr >= pkt.size()) { return false; }
            if (!jumped) {
                off    = cur + 2;
                jumped = true;
            }
            cur = ptr;
            continue;
        }
        ++cur;
        if (cur + len > pkt.size()) { return false; }
        if (!out_name.empty()) { out_name.push_back('.'); }
        out_name.append(reinterpret_cast<const char*>(pkt.data() + cur), len);
        cur += len;
    }
    return false;
}

bool iequals_prefix(std::string_view s, std::string_view prefix) noexcept
{
    if (s.size() < prefix.size()) { return false; }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') { a = static_cast<char>(a - 'A' + 'a'); }
        if (b >= 'A' && b <= 'Z') { b = static_cast<char>(b - 'A' + 'a'); }
        if (a != b) { return false; }
    }
    return true;
}

bool icontains(std::string_view haystack, std::string_view needle) noexcept
{
    if (needle.empty() || needle.size() > haystack.size()) { return false; }
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        if (iequals_prefix(haystack.substr(i), needle)) { return true; }
    }
    return false;
}

} // namespace

std::string build_oscquery_host_info_json(std::string_view service_name,
                                          std::string_view osc_ip,
                                          int              osc_udp_port)
{
    core::Json ext = core::Json::object();
    ext.set("ACCESS", true);
    ext.set("CLIPMODE", false);
    ext.set("RANGE", false);
    ext.set("TYPE", true);
    ext.set("VALUE", true);

    core::Json root = core::Json::object();
    root.set("NAME", std::string{service_name.empty() ? "VRC-RTT" : service_name});
    root.set("OSC_IP", std::string{osc_ip.empty() ? "127.0.0.1" : osc_ip});
    root.set("OSC_PORT", static_cast<std::int64_t>(osc_udp_port));
    root.set("OSC_TRANSPORT", "UDP");
    root.set("EXTENSIONS", std::move(ext));
    return root.dump();
}

std::string build_oscquery_root_json()
{
    core::Json mute_node = core::Json::object();
    mute_node.set("FULL_PATH", "/avatar/parameters/MuteSelf");
    mute_node.set("ACCESS", static_cast<std::int64_t>(2)); // Write-only (VRChat sends updates to us)
    mute_node.set("TYPE", "T");
    mute_node.set("DESCRIPTION", "VRChat microphone mute state");

    core::Json params_contents = core::Json::object();
    params_contents.set("MuteSelf", std::move(mute_node));

    core::Json params_node = core::Json::object();
    params_node.set("FULL_PATH", "/avatar/parameters");
    params_node.set("ACCESS", static_cast<std::int64_t>(0));
    params_node.set("CONTENTS", std::move(params_contents));

    core::Json avatar_contents = core::Json::object();
    avatar_contents.set("parameters", std::move(params_node));

    core::Json avatar_node = core::Json::object();
    avatar_node.set("FULL_PATH", "/avatar");
    avatar_node.set("ACCESS", static_cast<std::int64_t>(0));
    avatar_node.set("CONTENTS", std::move(avatar_contents));

    core::Json root_contents = core::Json::object();
    root_contents.set("avatar", std::move(avatar_node));

    core::Json root = core::Json::object();
    root.set("FULL_PATH", "/");
    root.set("ACCESS", static_cast<std::int64_t>(0));
    root.set("CONTENTS", std::move(root_contents));
    return root.dump();
}

std::vector<std::uint8_t> build_mdns_service_announcement(std::string_view service_name,
                                                          std::string_view service_type,
                                                          int              port,
                                                          std::uint32_t    ttl_sec)
{
    const std::string instance_full = std::format("{}.{}", service_name, service_type);
    const std::string host_name     = std::format("{}.local.", service_name);

    std::vector<std::uint8_t> pkt;
    pkt.reserve(256);

    // DNS Header: ID=0, Flags=0x8400 (Response + Authoritative), QD=0, AN=4 (PTR+SRV+TXT+A), NS=0, AR=0
    push_u16(pkt, 0);
    push_u16(pkt, 0x8400);
    push_u16(pkt, 0);
    push_u16(pkt, 4);
    push_u16(pkt, 0);
    push_u16(pkt, 0);

    // 1. PTR: <service_type> -> <instance_full>
    {
        push_dns_name(pkt, service_type);
        push_u16(pkt, k_dns_type_ptr);
        push_u16(pkt, k_dns_class_in);
        push_u32(pkt, ttl_sec);
        std::vector<std::uint8_t> rdata;
        push_dns_name(rdata, instance_full);
        push_u16(pkt, static_cast<std::uint16_t>(rdata.size()));
        pkt.insert(pkt.end(), rdata.begin(), rdata.end());
    }

    // 2. SRV: <instance_full> -> 0 0 <port> <host_name>
    {
        push_dns_name(pkt, instance_full);
        push_u16(pkt, k_dns_type_srv);
        push_u16(pkt, static_cast<std::uint16_t>(k_dns_class_in | 0x8000u)); // cache-flush
        push_u32(pkt, ttl_sec);
        std::vector<std::uint8_t> rdata;
        push_u16(rdata, 0); // priority
        push_u16(rdata, 0); // weight
        push_u16(rdata, static_cast<std::uint16_t>(std::clamp(port, 1, 65535)));
        push_dns_name(rdata, host_name);
        push_u16(pkt, static_cast<std::uint16_t>(rdata.size()));
        pkt.insert(pkt.end(), rdata.begin(), rdata.end());
    }

    // 3. TXT: <instance_full> -> "txtvers=1"
    {
        push_dns_name(pkt, instance_full);
        push_u16(pkt, k_dns_type_txt);
        push_u16(pkt, static_cast<std::uint16_t>(k_dns_class_in | 0x8000u));
        push_u32(pkt, ttl_sec);
        constexpr std::string_view k_txt = "txtvers=1";
        push_u16(pkt, static_cast<std::uint16_t>(1 + k_txt.size()));
        pkt.push_back(static_cast<std::uint8_t>(k_txt.size()));
        pkt.insert(pkt.end(), k_txt.begin(), k_txt.end());
    }

    // 4. A: <host_name> -> 127.0.0.1
    {
        push_dns_name(pkt, host_name);
        push_u16(pkt, k_dns_type_a);
        push_u16(pkt, static_cast<std::uint16_t>(k_dns_class_in | 0x8000u));
        push_u32(pkt, ttl_sec);
        push_u16(pkt, 4);
        pkt.push_back(127);
        pkt.push_back(0);
        pkt.push_back(0);
        pkt.push_back(1);
    }

    return pkt;
}

std::vector<std::uint8_t> build_mdns_ptr_query(std::string_view service_type)
{
    std::vector<std::uint8_t> pkt;
    pkt.reserve(64);
    push_u16(pkt, 0);
    push_u16(pkt, 0x0000); // Standard query
    push_u16(pkt, 1);      // QDCOUNT = 1
    push_u16(pkt, 0);
    push_u16(pkt, 0);
    push_u16(pkt, 0);
    push_dns_name(pkt, service_type);
    push_u16(pkt, k_dns_type_ptr);
    push_u16(pkt, k_dns_class_in);
    return pkt;
}

int parse_mdns_vrchat_osc_port(std::span<const std::uint8_t> pkt)
{
    if (pkt.size() < 12) { return 0; }
    const std::uint16_t flags = read_u16(pkt, 2);
    if ((flags & 0x8000u) == 0) { return 0; } // Ignore pure queries

    const std::uint16_t qd = read_u16(pkt, 4);
    const std::uint16_t an = read_u16(pkt, 6);
    const std::uint16_t ns = read_u16(pkt, 8);
    const std::uint16_t ar = read_u16(pkt, 10);

    std::size_t off = 12;
    std::string name;

    // Skip question section
    for (std::uint16_t i = 0; i < qd; ++i) {
        if (!read_dns_name(pkt, off, name) || off + 4 > pkt.size()) { return 0; }
        off += 4;
    }

    const std::size_t total_rr = static_cast<std::size_t>(an) + ns + ar;
    for (std::size_t i = 0; i < total_rr && off < pkt.size(); ++i) {
        if (!read_dns_name(pkt, off, name) || off + 10 > pkt.size()) { return 0; }
        const std::uint16_t rtype  = read_u16(pkt, off);
        const std::uint32_t ttl    = (static_cast<std::uint32_t>(read_u16(pkt, off + 4)) << 16) | read_u16(pkt, off + 6);
        const std::uint16_t rdlen  = read_u16(pkt, off + 8);
        off += 10;
        if (off + rdlen > pkt.size()) { return 0; }

        if (rtype == k_dns_type_srv && rdlen >= 6 && ttl > 0 &&
            iequals_prefix(name, "vrchat-client-") &&
            icontains(name, "._osc._udp.")) {
            const int port = static_cast<int>(read_u16(pkt, off + 4));
            if (port > 0 && port <= 65535) { return port; }
        }
        off += rdlen;
    }
    return 0;
}

OscQueryService::~OscQueryService()
{
    stop();
}

void OscQueryService::start(std::string service_name,
                            int         osc_recv_port,
                            std::function<void(int vrchat_send_port)> on_vrchat_port_found)
{
    stop();
    {
        const std::lock_guard lock{mu_};
        service_name_   = service_name.empty() ? "VRC-RTT" : std::move(service_name);
        on_vrchat_port_ = std::move(on_vrchat_port_found);
    }
    osc_recv_port_.store(osc_recv_port, std::memory_order_release);
    discovered_send_port_.store(0, std::memory_order_release);
    http_port_.store(0, std::memory_order_release);
    stop_req_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    http_thread_ = std::jthread{[this] { http_loop(); }};
    mdns_thread_ = std::jthread{[this] { mdns_loop(); }};
}

void OscQueryService::stop()
{
    stop_req_.store(true, std::memory_order_release);
    running_.store(false, std::memory_order_release);

    if (mdns_sock_ != ~std::uintptr_t{0}) {
        // Send polite mDNS goodbye (TTL=0) before closing
        send_mdns_announce(mdns_sock_, 0);
        ::closesocket(static_cast<SOCKET>(mdns_sock_));
        mdns_sock_ = ~std::uintptr_t{0};
    }
    if (http_sock_ != ~std::uintptr_t{0}) {
        ::closesocket(static_cast<SOCKET>(http_sock_));
        http_sock_ = ~std::uintptr_t{0};
    }
    if (http_thread_.joinable()) { http_thread_.join(); }
    if (mdns_thread_.joinable()) { mdns_thread_.join(); }
    http_port_.store(0, std::memory_order_release);
}

OscQueryStatus OscQueryService::status() const
{
    OscQueryStatus st{};
    st.running                     = running_.load(std::memory_order_acquire);
    st.http_port                   = http_port_.load(std::memory_order_acquire);
    st.advertised_osc_recv_port    = osc_recv_port_.load(std::memory_order_acquire);
    st.discovered_vrchat_send_port = discovered_send_port_.load(std::memory_order_acquire);
    if (!st.running) {
        st.summary = "Disabled";
    } else if (st.discovered_vrchat_send_port > 0) {
        st.summary = std::format("OSCQuery :{} · VRChat :{}", st.http_port, st.discovered_vrchat_send_port);
    } else if (st.http_port > 0) {
        st.summary = std::format("OSCQuery :{} · Advertising", st.http_port);
    } else {
        st.summary = "OSCQuery starting...";
    }
    return st;
}

void OscQueryService::http_loop()
{
    SOCKET ls = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) { return; }

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = 0; // OS assigns an available ephemeral localhost TCP port
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);

    if (::bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        ::listen(ls, 8) == SOCKET_ERROR) {
        ::closesocket(ls);
        return;
    }

    int len = sizeof(addr);
    if (::getsockname(ls, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        http_port_.store(static_cast<int>(::ntohs(addr.sin_port)), std::memory_order_release);
    }
    http_sock_ = static_cast<std::uintptr_t>(ls);
    core::log::info("OSC", "OSCQuery HTTP server listening on 127.0.0.1:{} (OSC UDP :{})",
                    http_port_.load(std::memory_order_acquire),
                    osc_recv_port_.load(std::memory_order_acquire));

    while (!stop_req_.load(std::memory_order_acquire)) {
        SOCKET cs = ::accept(ls, nullptr, nullptr);
        if (cs == INVALID_SOCKET) { break; }

        DWORD tv = 1500;
        ::setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
        ::setsockopt(cs, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

        char req_buf[2048]{};
        const int n = ::recv(cs, req_buf, sizeof(req_buf) - 1, 0);
        if (n > 0) {
            const std::string_view req{req_buf, static_cast<std::size_t>(n)};
            const std::size_t      eol = req.find("\r\n");
            const std::string_view line = (eol != std::string_view::npos) ? req.substr(0, eol) : req;

            std::string body;
            if (line.find("HOST_INFO") != std::string_view::npos) {
                std::string sname;
                {
                    const std::lock_guard lock{mu_};
                    sname = service_name_;
                }
                body = build_oscquery_host_info_json(sname, "127.0.0.1",
                                                     osc_recv_port_.load(std::memory_order_acquire));
            } else {
                body = build_oscquery_root_json();
            }

            const std::string resp = std::format(
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: application/json\r\n"
                "Content-Length: {}\r\n"
                "Connection: close\r\n\r\n{}",
                body.size(), body);
            (void)::send(cs, resp.data(), static_cast<int>(resp.size()), 0);
        }
        ::closesocket(cs);
    }
}

void OscQueryService::send_mdns_announce(std::uintptr_t sock_val, std::uint32_t ttl_sec)
{
    if (sock_val == ~std::uintptr_t{0}) { return; }
    const int hp = http_port_.load(std::memory_order_acquire);
    const int op = osc_recv_port_.load(std::memory_order_acquire);
    if (hp <= 0) { return; }

    std::string sname;
    {
        const std::lock_guard lock{mu_};
        sname = service_name_;
    }

    sockaddr_in mcast{};
    mcast.sin_family = AF_INET;
    mcast.sin_port   = ::htons(k_mdns_port);
    (void)::inet_pton(AF_INET, k_mdns_addr, &mcast.sin_addr);

    const auto s = static_cast<SOCKET>(sock_val);
    const auto pkt_json = build_mdns_service_announcement(sname, "_oscjson._tcp.local.", hp, ttl_sec);
    (void)::sendto(s, reinterpret_cast<const char*>(pkt_json.data()), static_cast<int>(pkt_json.size()), 0,
                   reinterpret_cast<const sockaddr*>(&mcast), sizeof(mcast));
    if (op > 0) {
        const auto pkt_osc = build_mdns_service_announcement(sname, "_osc._udp.local.", op, ttl_sec);
        (void)::sendto(s, reinterpret_cast<const char*>(pkt_osc.data()), static_cast<int>(pkt_osc.size()), 0,
                       reinterpret_cast<const sockaddr*>(&mcast), sizeof(mcast));
    }
}

void OscQueryService::mdns_loop()
{
    // Wait briefly for HTTP thread to bind its ephemeral port
    for (int i = 0; i < 40 && !stop_req_.load(std::memory_order_acquire) && http_port_.load(std::memory_order_acquire) == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (stop_req_.load(std::memory_order_acquire) || http_port_.load(std::memory_order_acquire) == 0) { return; }

    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { return; }

    BOOL reuse = TRUE;
    (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    DWORD tv = 500;
    (void)::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    sockaddr_in bind_addr{};
    bind_addr.sin_family      = AF_INET;
    bind_addr.sin_port        = ::htons(k_mdns_port);
    bind_addr.sin_addr.s_addr = ::htonl(INADDR_ANY);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
        // Fallback: bind an ephemeral socket just to send announcements/queries if 5353 is locked exclusively
        bind_addr.sin_port = 0;
        if (::bind(s, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
            ::closesocket(s);
            return;
        }
    }

    ip_mreq mreq{};
    (void)::inet_pton(AF_INET, k_mdns_addr, &mreq.imr_multiaddr);
    mreq.imr_interface.s_addr = ::htonl(INADDR_ANY);
    (void)::setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
    unsigned char loop = 1;
    (void)::setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop), sizeof(loop));

    mdns_sock_ = static_cast<std::uintptr_t>(s);

    sockaddr_in mcast{};
    mcast.sin_family = AF_INET;
    mcast.sin_port   = ::htons(k_mdns_port);
    (void)::inet_pton(AF_INET, k_mdns_addr, &mcast.sin_addr);

    const auto send_vrchat_query = [&] {
        const auto q = build_mdns_ptr_query("_osc._udp.local.");
        (void)::sendto(s, reinterpret_cast<const char*>(q.data()), static_cast<int>(q.size()), 0,
                       reinterpret_cast<const sockaddr*>(&mcast), sizeof(mcast));
    };

    send_mdns_announce(mdns_sock_, 120);
    send_vrchat_query();
    auto last_beacon = std::chrono::steady_clock::now();

    std::uint8_t buf[4096]{};
    while (!stop_req_.load(std::memory_order_acquire)) {
        const int n = ::recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0, nullptr, nullptr);
        if (n > 12) {
            const std::span<const std::uint8_t> pkt{buf, static_cast<std::size_t>(n)};
            const std::uint16_t flags = read_u16(pkt, 2);

            // If someone queries for _oscjson._tcp or _osc._udp, reply with our service announcement
            if ((flags & 0x8000u) == 0) {
                const std::string_view raw{reinterpret_cast<const char*>(buf), static_cast<std::size_t>(n)};
                if (raw.find("_oscjson") != std::string_view::npos || raw.find("_osc") != std::string_view::npos) {
                    send_mdns_announce(mdns_sock_, 120);
                }
            } else {
                const int vrc_port = parse_mdns_vrchat_osc_port(pkt);
                if (vrc_port > 0 && discovered_send_port_.exchange(vrc_port, std::memory_order_acq_rel) != vrc_port) {
                    core::log::info("OSC", "OSCQuery discovered VRChat OSC port :{}", vrc_port);
                    std::function<void(int)> cb;
                    {
                        const std::lock_guard lock{mu_};
                        cb = on_vrchat_port_;
                    }
                    if (cb) { cb(vrc_port); }
                }
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - last_beacon >= std::chrono::seconds(20)) {
            last_beacon = now;
            send_mdns_announce(mdns_sock_, 120);
            if (discovered_send_port_.load(std::memory_order_acquire) == 0) {
                send_vrchat_query();
            }
        }
    }
}

} // namespace vrctt::osc
