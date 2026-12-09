#include "core/http_client.hpp"

#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace vrctt::core {

namespace {

std::mutex g_cancel_mu;

struct HandleGuard {
    HINTERNET h{};
    ~HandleGuard()
    {
        if (h != nullptr) { ::WinHttpCloseHandle(h); }
    }
    HandleGuard() = default;
    explicit HandleGuard(HINTERNET v) noexcept : h{v} {}
    HandleGuard(const HandleGuard&)            = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;
    HandleGuard(HandleGuard&& o) noexcept : h{std::exchange(o.h, nullptr)} {}
    HandleGuard& operator=(HandleGuard&& o) noexcept
    {
        if (this != &o) {
            if (h != nullptr) { ::WinHttpCloseHandle(h); }
            h = std::exchange(o.h, nullptr);
        }
        return *this;
    }
};

struct CrackedUrl {
    bool          valid{};
    bool          https{};
    std::wstring  host;
    std::wstring  path_query;
    INTERNET_PORT port{};
};

CrackedUrl crack_url(std::string_view utf8_url)
{
    const std::wstring wurl = text::widen(utf8_url);
    URL_COMPONENTS     uc{};
    uc.dwStructSize      = sizeof(uc);
    uc.dwSchemeLength    = static_cast<DWORD>(-1);
    uc.dwHostNameLength  = static_cast<DWORD>(-1);
    uc.dwUrlPathLength   = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!::WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) { return {}; }

    CrackedUrl out;
    out.https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    if (uc.lpszHostName && uc.dwHostNameLength > 0) {
        out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    }
    if (uc.lpszUrlPath && uc.dwUrlPathLength > 0) {
        out.path_query.append(uc.lpszUrlPath, uc.dwUrlPathLength);
    }
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        out.path_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    if (out.path_query.empty()) { out.path_query = L"/"; }
    out.port  = uc.nPort;
    out.valid = !out.host.empty();
    return out;
}

std::string format_win32_error(DWORD err)
{
    switch (err) {
    case ERROR_WINHTTP_CANNOT_CONNECT:
        return "Cannot connect to server (not running or still starting up) [WinHTTP 12029]";
    case ERROR_WINHTTP_TIMEOUT:
        return "Timed out waiting for server response [WinHTTP 12002]";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return "Could not resolve server address (check URL or internet) [WinHTTP 12007]";
    case ERROR_WINHTTP_CONNECTION_ERROR:
        return "Connection reset or closed by server [WinHTTP 12030]";
    case ERROR_WINHTTP_INVALID_SERVER_RESPONSE:
        return "Invalid or empty response from server [WinHTTP 12152]";
    case ERROR_WINHTTP_SECURE_FAILURE:
        return "SSL/TLS handshake failed [WinHTTP 12175]";
    case ERROR_WINHTTP_OPERATION_CANCELLED:
        return "Request cancelled";
    default:
        return "Network error (WinHTTP " + std::to_string(err) + ")";
    }
}

void apply_headers(HINTERNET req, const std::vector<std::pair<std::string, std::string>>& headers)
{
    for (const auto& [k, v] : headers) {
        const std::wstring line = text::widen(k + ": " + v + "\r\n");
        ::WinHttpAddRequestHeaders(req, line.c_str(), static_cast<DWORD>(line.size()),
                                   WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
}

bool is_loopback_host(const std::wstring& host) noexcept
{
    return _wcsicmp(host.c_str(), L"127.0.0.1") == 0 ||
           _wcsicmp(host.c_str(), L"localhost") == 0 ||
           _wcsicmp(host.c_str(), L"::1") == 0 ||
           _wcsicmp(host.c_str(), L"[::1]") == 0;
}

// Persistent WinHTTP session & connection pool: keeps TCP + TLS 1.3 sessions warm across utterances
// (~150-350 ms latency saved per cloud translation request). WinHTTP session and connect handles are
// thread-safe for concurrent WinHttpOpenRequest calls.
class WinHttpPool {
public:
    static WinHttpPool& instance()
    {
        static WinHttpPool pool;
        return pool;
    }

    HINTERNET get_connection(const CrackedUrl& u, DWORD& err_out)
    {
        const bool        local = is_loopback_host(u.host);
        const std::wstring key  = (local ? L"L|" : L"R|") + u.host + L":" + std::to_wstring(u.port);

        const std::lock_guard lock{mu_};
        HINTERNET&            sess = local ? session_local_ : session_remote_;
        if (sess == nullptr) {
            sess = ::WinHttpOpen(L"VRC-RTT/0.1",
                                 local ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (sess == nullptr) {
                err_out = ::GetLastError();
                return nullptr;
            }
            if (!local) {
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
                DWORD http2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
                (void)::WinHttpSetOption(sess, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2, sizeof(http2));
#endif
                DWORD max_conns = 8;
                (void)::WinHttpSetOption(sess, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &max_conns, sizeof(max_conns));
            }
        }

        if (auto it = conns_.find(key); it != conns_.end() && it->second != nullptr) {
            return it->second;
        }
        // Keep connection map bounded (evict oldest entries if unusually many distinct hosts are queried).
        if (conns_.size() >= 32) {
            for (auto& [k, h] : conns_) {
                if (h != nullptr) { ::WinHttpCloseHandle(h); }
            }
            conns_.clear();
        }
        HINTERNET conn = ::WinHttpConnect(sess, u.host.c_str(), u.port, 0);
        if (conn == nullptr) {
            err_out = ::GetLastError();
            return nullptr;
        }
        conns_.emplace(key, conn);
        return conn;
    }

    ~WinHttpPool()
    {
        for (auto& [k, h] : conns_) {
            if (h != nullptr) { ::WinHttpCloseHandle(h); }
        }
        conns_.clear();
        if (session_remote_ != nullptr) { ::WinHttpCloseHandle(session_remote_); }
        if (session_local_ != nullptr) { ::WinHttpCloseHandle(session_local_); }
    }

private:
    WinHttpPool() = default;
    std::mutex                               mu_;
    HINTERNET                                session_remote_{nullptr};
    HINTERNET                                session_local_{nullptr};
    std::unordered_map<std::wstring, HINTERNET> conns_;
};

bool is_stale_keepalive_error(DWORD err) noexcept
{
    return err == ERROR_WINHTTP_CONNECTION_ERROR || err == ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
}

} // namespace

void CancelableDownload::request_cancel() noexcept
{
    cancel.store(true, std::memory_order_release);
    const std::lock_guard lock{g_cancel_mu};
    for (void* h : active_requests) {
        if (h != nullptr) {
            ::WinHttpCloseHandle(static_cast<HINTERNET>(h));
        }
    }
    active_requests.clear();
}

HttpResponse http_get_headers(std::string_view url,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              std::string_view user_agent,
                              int timeout_ms)
{
    HttpResponse res;
    const CrackedUrl u = crack_url(url);
    if (!u.valid) {
        res.error = "Invalid URL";
        return res;
    }

    DWORD     conn_err = 0;
    HINTERNET conn     = WinHttpPool::instance().get_connection(u, conn_err);
    if (!conn) {
        res.error = format_win32_error(conn_err);
        return res;
    }

    const DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        HandleGuard req{::WinHttpOpenRequest(conn, L"GET", u.path_query.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, flags)};
        if (!req.h) {
            res.error = format_win32_error(::GetLastError());
            return res;
        }
        ::WinHttpSetTimeouts(req.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

        DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        ::WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
#ifdef WINHTTP_OPTION_DECOMPRESSION
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        (void)::WinHttpSetOption(req.h, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
#endif
        if (!user_agent.empty()) {
            apply_headers(req.h, {{"User-Agent", std::string{user_agent}}});
        }
        if (!headers.empty()) {
            apply_headers(req.h, headers);
        }

        if (!::WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !::WinHttpReceiveResponse(req.h, nullptr)) {
            const DWORD err = ::GetLastError();
            if (attempt == 0 && is_stale_keepalive_error(err)) { continue; }
            res.error = format_win32_error(err);
            return res;
        }

        DWORD code = 0;
        DWORD sz   = sizeof(code);
        if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                  WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
            res.status_code = static_cast<int>(code);
        }

        res.body.clear();
        std::array<char, 8192> buf{};
        for (;;) {
            DWORD avail = 0;
            if (!::WinHttpQueryDataAvailable(req.h, &avail) || avail == 0) { break; }
            while (avail > 0) {
                const DWORD to_read = (std::min)(avail, static_cast<DWORD>(buf.size()));
                DWORD       read    = 0;
                if (!::WinHttpReadData(req.h, buf.data(), to_read, &read) || read == 0) { break; }
                res.body.append(buf.data(), read);
                avail -= read;
            }
        }
        return res;
    }
    return res;
}

HttpResponse http_get(std::string_view url, std::string_view user_agent, int timeout_ms)
{
    return http_get_headers(url, {}, user_agent, timeout_ms);
}

HttpResponse http_post_json(std::string_view url,
                            std::string_view json_body,
                            const std::vector<std::pair<std::string, std::string>>& headers,
                            int timeout_ms)
{
    HttpResponse res;
    const CrackedUrl u = crack_url(url);
    if (!u.valid) {
        res.error = "Invalid URL";
        return res;
    }

    DWORD     conn_err = 0;
    HINTERNET conn     = WinHttpPool::instance().get_connection(u, conn_err);
    if (!conn) {
        res.error = format_win32_error(conn_err);
        return res;
    }

    const DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        HandleGuard req{::WinHttpOpenRequest(conn, L"POST", u.path_query.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, flags)};
        if (!req.h) {
            res.error = format_win32_error(::GetLastError());
            return res;
        }
        ::WinHttpSetTimeouts(req.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

        apply_headers(req.h, {{"Content-Type", "application/json"}});
        apply_headers(req.h, headers);

        if (!::WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                  const_cast<char*>(json_body.data()), static_cast<DWORD>(json_body.size()),
                                  static_cast<DWORD>(json_body.size()), 0) ||
            !::WinHttpReceiveResponse(req.h, nullptr)) {
            const DWORD err = ::GetLastError();
            if (attempt == 0 && is_stale_keepalive_error(err)) { continue; }
            res.error = format_win32_error(err);
            return res;
        }

        DWORD code = 0;
        DWORD sz   = sizeof(code);
        if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                  WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
            res.status_code = static_cast<int>(code);
        }

        res.body.clear();
        std::array<char, 8192> buf{};
        for (;;) {
            DWORD avail = 0;
            if (!::WinHttpQueryDataAvailable(req.h, &avail) || avail == 0) { break; }
            while (avail > 0) {
                const DWORD to_read = (std::min)(avail, static_cast<DWORD>(buf.size()));
                DWORD       read    = 0;
                if (!::WinHttpReadData(req.h, buf.data(), to_read, &read) || read == 0) { break; }
                res.body.append(buf.data(), read);
                avail -= read;
            }
        }
        return res;
    }
    return res;
}

SseResult http_post_sse(std::string_view url,
                        std::string_view json_body,
                        const std::vector<std::pair<std::string, std::string>>& headers,
                        const std::function<bool(std::string_view data_line)>& on_data_line,
                        const std::function<void(std::string_view full_body)>& on_non_sse_body,
                        std::atomic<bool>* cancel_flag,
                        int timeout_ms)
{
    SseResult out;
    const CrackedUrl u = crack_url(url);
    if (!u.valid) {
        out.error = "Invalid URL";
        return out;
    }

    DWORD     conn_err = 0;
    HINTERNET conn     = WinHttpPool::instance().get_connection(u, conn_err);
    if (!conn) {
        out.error = format_win32_error(conn_err);
        return out;
    }

    const DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    HandleGuard req;
    for (int attempt = 0; attempt < 2; ++attempt) {
        req = HandleGuard{::WinHttpOpenRequest(conn, L"POST", u.path_query.c_str(), nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags)};
        if (!req.h) {
            out.error = format_win32_error(::GetLastError());
            return out;
        }
        ::WinHttpSetTimeouts(req.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

        apply_headers(req.h, {{"Content-Type", "application/json"}, {"Accept", "text/event-stream"}});
        apply_headers(req.h, headers);

        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
            out.cancelled = true;
            return out;
        }

        if (!::WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                  const_cast<char*>(json_body.data()), static_cast<DWORD>(json_body.size()),
                                  static_cast<DWORD>(json_body.size()), 0) ||
            !::WinHttpReceiveResponse(req.h, nullptr)) {
            const DWORD err = ::GetLastError();
            if (attempt == 0 && is_stale_keepalive_error(err)) { continue; }
            out.error = format_win32_error(err);
            return out;
        }
        break;
    }

    DWORD code = 0;
    DWORD sz   = sizeof(code);
    if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
        out.status_code = static_cast<int>(code);
    }

    wchar_t ctype[256]{};
    DWORD   ct_sz = sizeof(ctype);
    bool    is_sse = false;
    if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                              ctype, &ct_sz, WINHTTP_NO_HEADER_INDEX)) {
        const std::string ct = text::to_lower_ascii(text::narrow(ctype));
        is_sse               = ct.find("text/event-stream") != std::string::npos;
    }

    std::string            line_buf;
    std::string            full_buf;
    std::array<char, 4096> chunk{};
    bool                   stopped = false;

    while (!stopped) {
        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
            out.cancelled = true;
            return out;
        }
        DWORD avail = 0;
        if (!::WinHttpQueryDataAvailable(req.h, &avail)) {
            out.error = format_win32_error(::GetLastError());
            break;
        }
        if (avail == 0) { break; }
        while (avail > 0) {
            const DWORD to_read = (std::min)(avail, static_cast<DWORD>(chunk.size()));
            DWORD       read    = 0;
            if (!::WinHttpReadData(req.h, chunk.data(), to_read, &read) || read == 0) {
                avail = 0;
                break;
            }
            avail -= read;

            if (!is_sse || out.status_code < 200 || out.status_code >= 300) {
                full_buf.append(chunk.data(), read);
                continue;
            }

            line_buf.append(chunk.data(), read);
            std::size_t nl = 0;
            while ((nl = line_buf.find('\n')) != std::string::npos) {
                std::string_view line = std::string_view{line_buf}.substr(0, nl);
                if (!line.empty() && line.back() == '\r') { line.remove_suffix(1); }
                if (line.starts_with("data:")) {
                    std::string_view payload = text::trim(line.substr(5));
                    if (payload == "[DONE]") {
                        stopped = true;
                        break;
                    }
                    if (!payload.empty() && on_data_line && !on_data_line(payload)) {
                        stopped = true;
                        break;
                    }
                }
                line_buf.erase(0, nl + 1);
            }
            if (stopped) { break; }
        }
    }

    if (!is_sse || out.status_code < 200 || out.status_code >= 300) {
        if (out.status_code >= 200 && out.status_code < 300) {
            if (on_non_sse_body) { on_non_sse_body(full_buf); }
        } else {
            out.raw_error_body = std::move(full_buf);
            if (out.error.empty()) { out.error = "HTTP " + std::to_string(out.status_code); }
        }
    }
    return out;
}

namespace {

void enable_fast_winhttp_options(HINTERNET session) noexcept
{
    if (!session) { return; }
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
    DWORD proto = WINHTTP_PROTOCOL_FLAG_HTTP2;
    (void)::WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &proto, sizeof(proto));
#endif
    DWORD max_conns = 16;
    (void)::WinHttpSetOption(session, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &max_conns, sizeof(max_conns));
}

struct ScopedActiveRequest {
    CancelableDownload& ctrl;
    HINTERNET           h{nullptr};

    ScopedActiveRequest(CancelableDownload& c, HINTERNET req) noexcept : ctrl{c}
    {
        const std::lock_guard lock{g_cancel_mu};
        if (ctrl.cancel.load(std::memory_order_acquire)) {
            if (req != nullptr) { ::WinHttpCloseHandle(req); }
            return;
        }
        h = req;
        if (h != nullptr) {
            ctrl.active_requests.push_back(h);
        }
    }
    ~ScopedActiveRequest() { close(); }
    ScopedActiveRequest(const ScopedActiveRequest&)            = delete;
    ScopedActiveRequest& operator=(const ScopedActiveRequest&) = delete;

    void close() noexcept
    {
        if (h == nullptr) { return; }
        HINTERNET to_close = nullptr;
        {
            const std::lock_guard lock{g_cancel_mu};
            auto it = std::find(ctrl.active_requests.begin(), ctrl.active_requests.end(), static_cast<void*>(h));
            if (it != ctrl.active_requests.end()) {
                ctrl.active_requests.erase(it);
                to_close = h;
            }
            h = nullptr;
        }
        if (to_close != nullptr) {
            ::WinHttpCloseHandle(to_close);
        }
    }
};

std::uint64_t fnv1a_64(std::string_view s) noexcept
{
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

struct RangeProbeResult {
    bool          supported{};
    bool          cancelled{};
    int           status_code{};
    std::uint64_t total_size{};
    std::string   final_url;
    std::string   error;
};

RangeProbeResult probe_range_download(std::string_view url, CancelableDownload& control, int timeout_ms)
{
    RangeProbeResult out;
    const CrackedUrl u = crack_url(url);
    if (!u.valid) {
        out.error = "Invalid URL";
        return out;
    }

    HandleGuard session{::WinHttpOpen(L"VRC-RTT-Downloader/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) {
        out.error = format_win32_error(::GetLastError());
        return out;
    }
    enable_fast_winhttp_options(session.h);
    ::WinHttpSetTimeouts(session.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HandleGuard conn{::WinHttpConnect(session.h, u.host.c_str(), u.port, 0)};
    if (!conn.h) {
        out.error = format_win32_error(::GetLastError());
        return out;
    }

    const DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET   raw   = ::WinHttpOpenRequest(conn.h, L"GET", u.path_query.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!raw) {
        out.error = format_win32_error(::GetLastError());
        return out;
    }
    ScopedActiveRequest req{control, raw};
    if (!req.h) {
        out.cancelled = true;
        return out;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    ::WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    static constexpr wchar_t kRangeProbeHdr[] = L"Range: bytes=0-0\r\n";
    if (!::WinHttpSendRequest(req.h, kRangeProbeHdr, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(req.h, nullptr)) {
        const DWORD err = ::GetLastError();
        if (control.cancel.load(std::memory_order_acquire)) {
            out.cancelled = true;
        } else {
            out.error = format_win32_error(err);
        }
        return out;
    }

    DWORD code = 0;
    DWORD sz   = sizeof(code);
    if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
        out.status_code = static_cast<int>(code);
    }

    if (out.status_code == 206) {
        wchar_t cr_buf[128]{};
        DWORD   cr_sz = sizeof(cr_buf);
        if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                                  cr_buf, &cr_sz, WINHTTP_NO_HEADER_INDEX)) {
            out.total_size = parse_content_range_total(text::narrow(cr_buf));
        }
        if (out.total_size > 0) {
            out.supported = true;
            DWORD url_bytes = 0;
            ::WinHttpQueryOption(req.h, WINHTTP_OPTION_URL, nullptr, &url_bytes);
            if (url_bytes > sizeof(wchar_t)) {
                std::wstring final_w(url_bytes / sizeof(wchar_t), L'\0');
                if (::WinHttpQueryOption(req.h, WINHTTP_OPTION_URL, final_w.data(), &url_bytes)) {
                    while (!final_w.empty() && final_w.back() == L'\0') { final_w.pop_back(); }
                    out.final_url = text::narrow(final_w);
                }
            }
        }
    }
    if (out.final_url.empty()) {
        out.final_url = std::string{url};
    }
    return out;
}

DownloadResult download_single_stream(std::string_view url,
                                      const std::filesystem::path& dest_p,
                                      const std::function<void(std::uint64_t done, std::uint64_t total)>& on_progress,
                                      CancelableDownload& control,
                                      int timeout_ms)
{
    DownloadResult res;
    const CrackedUrl u = crack_url(url);
    if (!u.valid) {
        res.error = "Invalid URL";
        return res;
    }

    const std::wstring tmp_w = dest_p.wstring() + L".tmp";
    ::DeleteFileW(tmp_w.c_str());

    HandleGuard session{::WinHttpOpen(L"VRC-RTT-Downloader/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) {
        res.error = format_win32_error(::GetLastError());
        return res;
    }
    enable_fast_winhttp_options(session.h);
    ::WinHttpSetTimeouts(session.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HandleGuard conn{::WinHttpConnect(session.h, u.host.c_str(), u.port, 0)};
    if (!conn.h) {
        res.error = format_win32_error(::GetLastError());
        return res;
    }

    const DWORD flags   = u.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET   raw_req = ::WinHttpOpenRequest(conn.h, L"GET", u.path_query.c_str(), nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!raw_req) {
        res.error = format_win32_error(::GetLastError());
        return res;
    }
    ScopedActiveRequest req{control, raw_req};
    if (!req.h) {
        res.cancelled = true;
        return res;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    ::WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (!::WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(req.h, nullptr)) {
        const DWORD err = ::GetLastError();
        if (control.cancel.load(std::memory_order_acquire)) {
            res.cancelled = true;
        } else {
            res.error = format_win32_error(err);
        }
        return res;
    }

    DWORD code = 0;
    DWORD sz   = sizeof(code);
    if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
        res.status_code = static_cast<int>(code);
    }
    if (res.status_code < 200 || res.status_code >= 300) {
        res.error = "HTTP " + std::to_string(res.status_code);
        return res;
    }

    std::uint64_t total_bytes = 0;
    wchar_t       len_buf[64]{};
    DWORD         len_sz = sizeof(len_buf);
    if (::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                              len_buf, &len_sz, WINHTTP_NO_HEADER_INDEX)) {
        total_bytes = _wcstoui64(len_buf, nullptr, 10);
    }

    FILE* fp = nullptr;
    _wfopen_s(&fp, tmp_w.c_str(), L"wb");
    if (fp == nullptr) {
        res.error = "Cannot open temp file for writing";
        return res;
    }
    (void)std::setvbuf(fp, nullptr, _IOFBF, 512u * 1024u);

    std::vector<char> buf(256u * 1024u);
    std::uint64_t     written         = 0;
    bool              read_ok         = true;
    auto              last_prog       = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
    constexpr auto    k_prog_interval = std::chrono::milliseconds(40);

    for (;;) {
        if (control.cancel.load(std::memory_order_acquire)) {
            res.cancelled = true;
            read_ok       = false;
            break;
        }
        DWORD got = 0;
        if (!::WinHttpReadData(req.h, buf.data(), static_cast<DWORD>(buf.size()), &got)) {
            const DWORD err = ::GetLastError();
            if (control.cancel.load(std::memory_order_acquire)) {
                res.cancelled = true;
            } else {
                res.error = format_win32_error(err);
            }
            read_ok = false;
            break;
        }
        if (got == 0) { break; }
        if (std::fwrite(buf.data(), 1, got, fp) != got) {
            res.error = "Disk write failed";
            read_ok   = false;
            break;
        }
        written += got;
        if (on_progress) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_prog >= k_prog_interval) {
                last_prog = now;
                on_progress(written, total_bytes);
            }
        }
    }
    if (read_ok && !res.cancelled && on_progress) {
        on_progress(written, total_bytes);
    }

    std::fclose(fp);
    req.close();

    if (!read_ok || res.cancelled) {
        ::DeleteFileW(tmp_w.c_str());
        return res;
    }

    if (total_bytes > 0 && written != total_bytes) {
        ::DeleteFileW(tmp_w.c_str());
        res.error = "Truncated download";
        return res;
    }

    if (!::MoveFileExW(tmp_w.c_str(), dest_p.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        ::DeleteFileW(tmp_w.c_str());
        res.error = "Failed to finalize downloaded file";
        return res;
    }

    res.ok            = true;
    res.bytes_written = written;
    return res;
}

struct ResumeMetaHeader {
    char          magic[8];
    std::uint64_t total_size;
    std::uint32_t chunk_size;
    std::uint32_t num_chunks;
    std::uint64_t url_hash;
};

bool load_resume_meta(const std::wstring&        meta_w,
                      std::uint64_t              total_size,
                      std::uint32_t              chunk_size,
                      std::uint32_t              num_chunks,
                      std::uint64_t              url_hash,
                      std::vector<std::uint8_t>& bitmap_out)
{
    std::ifstream ifs{std::filesystem::path{meta_w}, std::ios::binary};
    if (!ifs.is_open()) { return false; }
    ResumeMetaHeader hdr{};
    if (!ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr))) { return false; }
    if (std::memcmp(hdr.magic, "VRCDL01\0", 8) != 0) { return false; }
    if (hdr.total_size != total_size || hdr.chunk_size != chunk_size ||
        hdr.num_chunks != num_chunks || hdr.url_hash != url_hash) {
        return false;
    }
    std::vector<std::uint8_t> bm(num_chunks, 0);
    if (!ifs.read(reinterpret_cast<char*>(bm.data()), static_cast<std::streamsize>(bm.size()))) {
        return false;
    }
    bitmap_out = std::move(bm);
    return true;
}

void save_resume_meta(const std::wstring&              meta_w,
                      std::uint64_t                    total_size,
                      std::uint32_t                    chunk_size,
                      std::uint64_t                    url_hash,
                      const std::vector<std::uint8_t>& bitmap)
{
    ResumeMetaHeader hdr{};
    std::memcpy(hdr.magic, "VRCDL01\0", 8);
    hdr.total_size = total_size;
    hdr.chunk_size = chunk_size;
    hdr.num_chunks = static_cast<std::uint32_t>(bitmap.size());
    hdr.url_hash   = url_hash;

    std::ofstream ofs{std::filesystem::path{meta_w}, std::ios::binary | std::ios::trunc};
    if (!ofs.is_open()) { return; }
    ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    ofs.write(reinterpret_cast<const char*>(bitmap.data()), static_cast<std::streamsize>(bitmap.size()));
    ofs.flush();
}

DownloadResult download_parallel_resumable(std::string_view orig_url,
                                           std::string_view final_url,
                                           std::uint64_t    total_size,
                                           const std::filesystem::path& dest_p,
                                           const std::function<void(std::uint64_t done, std::uint64_t total)>& on_progress,
                                           CancelableDownload& control,
                                           int timeout_ms)
{
    DownloadResult res;
    res.status_code = 206;

    constexpr std::uint32_t k_chunk_size  = 4u * 1024u * 1024u; // 4 MiB dynamic work-stealing chunks
    constexpr std::size_t   k_max_workers = 6u;

    const auto          chunks     = compute_download_chunks(total_size, k_chunk_size);
    const std::uint32_t num_chunks = static_cast<std::uint32_t>(chunks.size());
    const std::uint64_t url_hash   = fnv1a_64(orig_url);

    const std::wstring tmp_w  = dest_p.wstring() + L".tmp";
    const std::wstring meta_w = dest_p.wstring() + L".tmp.meta";

    std::vector<std::uint8_t> bitmap(num_chunks, 0);
    std::error_code           ec;
    bool                      resumed = false;
    if (std::filesystem::is_regular_file(tmp_w, ec) &&
        std::filesystem::file_size(tmp_w, ec) == total_size &&
        load_resume_meta(meta_w, total_size, k_chunk_size, num_chunks, url_hash, bitmap)) {
        resumed = true;
    }

    if (!resumed) {
        ::DeleteFileW(meta_w.c_str());
        HANDLE hcreate = ::CreateFileW(tmp_w.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hcreate == INVALID_HANDLE_VALUE) {
            res.error = "Cannot create temp file for writing";
            return res;
        }
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(total_size);
        const bool sized = ::SetFilePointerEx(hcreate, li, nullptr, FILE_BEGIN) && ::SetEndOfFile(hcreate);
        ::CloseHandle(hcreate);
        if (!sized) {
            ::DeleteFileW(tmp_w.c_str());
            res.error = "Failed to preallocate temp file (check free disk space)";
            return res;
        }
        std::fill(bitmap.begin(), bitmap.end(), std::uint8_t{0});
        save_resume_meta(meta_w, total_size, k_chunk_size, url_hash, bitmap);
    }

    std::vector<std::uint32_t> pending;
    pending.reserve(num_chunks);
    std::uint64_t initial_done = 0;
    for (std::uint32_t i = 0; i < num_chunks; ++i) {
        if (bitmap[i] == 1) {
            initial_done += (chunks[i].second - chunks[i].first + 1ULL);
        } else {
            pending.push_back(i);
        }
    }

    if (on_progress && initial_done > 0) {
        on_progress(initial_done, total_size);
    }

    if (!pending.empty()) {
        std::atomic<std::size_t>   next_work{0};
        std::atomic<std::uint64_t> live_done{initial_done};
        std::atomic<bool>          fatal_fail{false};
        std::mutex                 err_mu;
        std::string                first_err;
        std::mutex                 meta_mu;
        std::mutex                 prog_mu;
        auto                       last_prog = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
        constexpr auto             k_prog_interval = std::chrono::milliseconds(40);

        const std::string orig_url_s{orig_url};
        const std::string final_url_s{final_url};

        auto report_progress = [&](bool force) {
            if (!on_progress) { return; }
            const std::lock_guard lock{prog_mu};
            const auto now = std::chrono::steady_clock::now();
            if (force || now - last_prog >= k_prog_interval) {
                last_prog = now;
                on_progress((std::min)(live_done.load(std::memory_order_acquire), total_size), total_size);
            }
        };

        auto worker_fn = [&] {
            HANDLE hfile = ::CreateFileW(tmp_w.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hfile == INVALID_HANDLE_VALUE) {
                if (!fatal_fail.exchange(true, std::memory_order_acq_rel)) {
                    const std::lock_guard lock{err_mu};
                    first_err = "Failed to open temp file for parallel write";
                }
                return;
            }
            struct FileCloser {
                HANDLE h;
                ~FileCloser() { if (h != INVALID_HANDLE_VALUE) { ::CloseHandle(h); } }
            } fcloser{hfile};

            // Independent WinHTTP session per worker => independent TCP/TLS socket per worker.
            HandleGuard session{::WinHttpOpen(L"VRC-RTT-Downloader/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
            if (!session.h) {
                if (!fatal_fail.exchange(true, std::memory_order_acq_rel)) {
                    const std::lock_guard lock{err_mu};
                    first_err = format_win32_error(::GetLastError());
                }
                return;
            }
            enable_fast_winhttp_options(session.h);
            ::WinHttpSetTimeouts(session.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

            std::wstring cached_host;
            INTERNET_PORT cached_port = 0;
            HandleGuard  conn;
            std::vector<char> buf(256u * 1024u);

            for (;;) {
                if (control.cancel.load(std::memory_order_acquire) || fatal_fail.load(std::memory_order_acquire)) {
                    break;
                }
                const std::size_t wi = next_work.fetch_add(1, std::memory_order_acq_rel);
                if (wi >= pending.size()) { break; }

                const std::uint32_t ci           = pending[wi];
                const std::uint64_t c_start      = chunks[ci].first;
                const std::uint64_t c_end        = chunks[ci].second;
                const std::uint64_t expected_len = c_end - c_start + 1ULL;

                bool        chunk_ok = false;
                std::string last_chunk_err;

                for (int attempt = 0; attempt < 4 && !chunk_ok; ++attempt) {
                    if (control.cancel.load(std::memory_order_acquire) || fatal_fail.load(std::memory_order_acquire)) {
                        break;
                    }
                    if (attempt > 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(300 * attempt));
                        conn = HandleGuard{};
                        cached_host.clear();
                    }

                    // On retry >= 2, fall back to original URL in case a pre-signed redirect URL expired.
                    const std::string& use_url = (attempt < 2) ? final_url_s : orig_url_s;
                    const CrackedUrl   cu      = crack_url(use_url);
                    if (!cu.valid) {
                        last_chunk_err = "Invalid URL";
                        break;
                    }
                    if (!conn.h || cached_host != cu.host || cached_port != cu.port) {
                        conn        = HandleGuard{::WinHttpConnect(session.h, cu.host.c_str(), cu.port, 0)};
                        cached_host = cu.host;
                        cached_port = cu.port;
                    }
                    if (!conn.h) {
                        last_chunk_err = format_win32_error(::GetLastError());
                        continue;
                    }

                    const DWORD flags = cu.https ? WINHTTP_FLAG_SECURE : 0;
                    HINTERNET   raw   = ::WinHttpOpenRequest(conn.h, L"GET", cu.path_query.c_str(), nullptr,
                                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
                    if (!raw) {
                        last_chunk_err = format_win32_error(::GetLastError());
                        continue;
                    }
                    ScopedActiveRequest req{control, raw};
                    if (!req.h) { break; }

                    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
                    ::WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

                    const std::wstring rng_hdr = std::format(L"Range: bytes={}-{}\r\n", c_start, c_end);
                    if (!::WinHttpSendRequest(req.h, rng_hdr.c_str(), static_cast<DWORD>(-1),
                                              WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                        !::WinHttpReceiveResponse(req.h, nullptr)) {
                        last_chunk_err = format_win32_error(::GetLastError());
                        continue;
                    }

                    DWORD sc = 0;
                    DWORD sz = sizeof(sc);
                    ::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                          WINHTTP_HEADER_NAME_BY_INDEX, &sc, &sz, WINHTTP_NO_HEADER_INDEX);
                    if (sc != 206 && !(sc == 200 && c_start == 0 && expected_len == total_size)) {
                        last_chunk_err = "HTTP " + std::to_string(sc);
                        continue;
                    }

                    LARGE_INTEGER seek_pos{};
                    seek_pos.QuadPart = static_cast<LONGLONG>(c_start);
                    if (!::SetFilePointerEx(hfile, seek_pos, nullptr, FILE_BEGIN)) {
                        last_chunk_err = "Disk seek failed";
                        break;
                    }

                    std::uint64_t chunk_written = 0;
                    bool          io_ok         = true;
                    while (chunk_written < expected_len) {
                        if (control.cancel.load(std::memory_order_acquire) || fatal_fail.load(std::memory_order_acquire)) {
                            io_ok = false;
                            break;
                        }
                        const DWORD want = static_cast<DWORD>(
                            (std::min)(static_cast<std::uint64_t>(buf.size()), expected_len - chunk_written));
                        DWORD got = 0;
                        if (!::WinHttpReadData(req.h, buf.data(), want, &got)) {
                            last_chunk_err = format_win32_error(::GetLastError());
                            io_ok          = false;
                            break;
                        }
                        if (got == 0) { break; }

                        DWORD wrote = 0;
                        if (!::WriteFile(hfile, buf.data(), got, &wrote, nullptr) || wrote != got) {
                            last_chunk_err = "Disk write failed";
                            io_ok          = false;
                            break;
                        }
                        chunk_written += got;
                        live_done.fetch_add(got, std::memory_order_relaxed);
                        report_progress(false);
                    }

                    if (io_ok && chunk_written == expected_len) {
                        chunk_ok = true;
                        {
                            const std::lock_guard lock{meta_mu};
                            bitmap[ci] = 1;
                            save_resume_meta(meta_w, total_size, k_chunk_size, url_hash, bitmap);
                        }
                    } else {
                        if (chunk_written > 0) {
                            live_done.fetch_sub(chunk_written, std::memory_order_relaxed);
                        }
                        if (last_chunk_err.empty()) {
                            last_chunk_err = "Truncated chunk response";
                        }
                    }
                }

                if (!chunk_ok && !control.cancel.load(std::memory_order_acquire)) {
                    if (!fatal_fail.exchange(true, std::memory_order_acq_rel)) {
                        const std::lock_guard lock{err_mu};
                        first_err = last_chunk_err.empty() ? "Parallel chunk download failed" : last_chunk_err;
                    }
                    break;
                }
            }
        };

        const std::size_t n_workers = (std::min)(k_max_workers, pending.size());
        std::vector<std::thread> workers;
        workers.reserve(n_workers);
        for (std::size_t i = 0; i < n_workers; ++i) {
            workers.emplace_back(worker_fn);
        }
        for (auto& t : workers) {
            if (t.joinable()) { t.join(); }
        }

        if (control.cancel.load(std::memory_order_acquire)) {
            res.cancelled = true;
            ::DeleteFileW(tmp_w.c_str());
            ::DeleteFileW(meta_w.c_str());
            return res;
        }
        if (fatal_fail.load(std::memory_order_acquire)) {
            // Preserve `.tmp` + `.tmp.meta` on transient failure so the user can resume cleanly!
            const std::lock_guard lock{err_mu};
            res.error = first_err.empty() ? "Download interrupted (click Download again to resume)" : first_err;
            return res;
        }
        report_progress(true);
    }

    for (std::uint8_t done_bit : bitmap) {
        if (done_bit != 1) {
            res.error = "Incomplete download (click Download again to resume)";
            return res;
        }
    }

    ::DeleteFileW(meta_w.c_str());
    if (!::MoveFileExW(tmp_w.c_str(), dest_p.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        res.error = "Failed to finalize downloaded file";
        return res;
    }

    res.ok            = true;
    res.bytes_written = total_size;
    return res;
}

} // namespace

std::uint64_t parse_content_range_total(std::string_view content_range) noexcept
{
    const std::size_t slash = content_range.rfind('/');
    if (slash == std::string_view::npos || slash + 1 >= content_range.size()) { return 0; }
    const std::string_view tail = text::trim(content_range.substr(slash + 1));
    if (tail.empty() || tail == "*") { return 0; }
    std::uint64_t val = 0;
    for (char c : tail) {
        if (c < '0' || c > '9') { return 0; }
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (val > (UINT64_MAX - digit) / 10ULL) { return 0; }
        val = val * 10ULL + digit;
    }
    return val;
}

std::vector<std::pair<std::uint64_t, std::uint64_t>>
compute_download_chunks(std::uint64_t total_size, std::uint32_t chunk_size)
{
    std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
    if (total_size == 0 || chunk_size == 0) { return out; }
    std::uint64_t pos = 0;
    while (pos < total_size) {
        const std::uint64_t len = (std::min)(static_cast<std::uint64_t>(chunk_size), total_size - pos);
        out.emplace_back(pos, pos + len - 1ULL);
        pos += len;
    }
    return out;
}

DownloadResult http_download_file(std::string_view url,
                                    std::string_view dest_path,
                                    const std::function<void(std::uint64_t done, std::uint64_t total)>& on_progress,
                                    CancelableDownload& control,
                                    int timeout_ms)
{
    const std::filesystem::path dest_p{text::widen(dest_path)};
    if (dest_p.has_parent_path()) {
        (void)paths::ensure_dir(text::narrow(dest_p.parent_path().wstring()));
    }

    // Use 6-connection parallel resumable Range downloads for files >= 4 MiB whenever the server supports HTTP 206.
    constexpr std::uint64_t k_parallel_threshold = 4ULL * 1024ULL * 1024ULL;
    const RangeProbeResult  probe                = probe_range_download(url, control, timeout_ms);
    if (probe.cancelled) {
        DownloadResult res;
        res.cancelled = true;
        return res;
    }
    if (probe.supported && probe.total_size >= k_parallel_threshold) {
        return download_parallel_resumable(url, probe.final_url, probe.total_size, dest_p, on_progress, control, timeout_ms);
    }

    return download_single_stream(url, dest_p, on_progress, control, timeout_ms);
}

std::string sha256_file_hex(std::string_view path)
{
    FILE* f = nullptr;
    _wfopen_s(&f, text::widen(path).c_str(), L"rb");
    if (f == nullptr) { return {}; }

    BCRYPT_ALG_HANDLE  alg  = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        std::fclose(f);
        return {};
    }
    DWORD hash_len = 0;
    DWORD cb       = 0;
    ::BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_len), sizeof(hash_len), &cb, 0);
    std::vector<std::uint8_t> digest(hash_len);

    if (::BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
        ::BCryptCloseAlgorithmProvider(alg, 0);
        std::fclose(f);
        return {};
    }

    std::array<std::uint8_t, 65536> buf{};
    for (;;) {
        const std::size_t n = std::fread(buf.data(), 1, buf.size(), f);
        if (n == 0) { break; }
        ::BCryptHashData(hash, buf.data(), static_cast<ULONG>(n), 0);
    }
    std::fclose(f);

    std::string hex;
    if (::BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0) {
        static constexpr char kHex[] = "0123456789abcdef";
        hex.reserve(digest.size() * 2);
        for (std::uint8_t b : digest) {
            hex.push_back(kHex[b >> 4]);
            hex.push_back(kHex[b & 0xf]);
        }
    }
    ::BCryptDestroyHash(hash);
    ::BCryptCloseAlgorithmProvider(alg, 0);
    return hex;
}

} // namespace vrctt::core
