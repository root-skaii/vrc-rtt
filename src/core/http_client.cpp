#include "core/http_client.hpp"

#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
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
    return "WinHTTP error " + std::to_string(err);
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
    if (active_request != nullptr) {
        ::WinHttpCloseHandle(static_cast<HINTERNET>(active_request));
        active_request = nullptr;
    }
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

DownloadResult http_download_file(std::string_view url,
                                    std::string_view dest_path,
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

    const std::filesystem::path dest_p{text::widen(dest_path)};
    if (dest_p.has_parent_path()) {
        (void)paths::ensure_dir(text::narrow(dest_p.parent_path().wstring()));
    }
    const std::wstring tmp_w = dest_p.wstring() + L".tmp";
    ::DeleteFileW(tmp_w.c_str());

    HandleGuard session{::WinHttpOpen(L"VRC-RTT-Downloader/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) {
        res.error = format_win32_error(::GetLastError());
        return res;
    }
    ::WinHttpSetTimeouts(session.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HandleGuard conn{::WinHttpConnect(session.h, u.host.c_str(), u.port, 0)};
    if (!conn.h) {
        res.error = format_win32_error(::GetLastError());
        return res;
    }

    const DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET   raw_req = ::WinHttpOpenRequest(conn.h, L"GET", u.path_query.c_str(), nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!raw_req) {
        res.error = format_win32_error(::GetLastError());
        return res;
    }

    {
        const std::lock_guard lock{g_cancel_mu};
        if (control.cancel.load(std::memory_order_acquire)) {
            ::WinHttpCloseHandle(raw_req);
            res.cancelled = true;
            return res;
        }
        control.active_request = raw_req;
    }

    auto clear_active = [&] {
        const std::lock_guard lock{g_cancel_mu};
        if (control.active_request == raw_req) {
            ::WinHttpCloseHandle(raw_req);
            control.active_request = nullptr;
        }
        raw_req = nullptr;
    };

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    ::WinHttpSetOption(raw_req, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (!::WinHttpSendRequest(raw_req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(raw_req, nullptr)) {
        const DWORD err = ::GetLastError();
        clear_active();
        if (control.cancel.load(std::memory_order_acquire)) {
            res.cancelled = true;
        } else {
            res.error = format_win32_error(err);
        }
        return res;
    }

    DWORD code = 0;
    DWORD sz   = sizeof(code);
    if (::WinHttpQueryHeaders(raw_req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
        res.status_code = static_cast<int>(code);
    }
    if (res.status_code < 200 || res.status_code >= 300) {
        clear_active();
        res.error = "HTTP " + std::to_string(res.status_code);
        return res;
    }

    std::uint64_t total_bytes = 0;
    wchar_t       len_buf[64]{};
    DWORD         len_sz = sizeof(len_buf);
    if (::WinHttpQueryHeaders(raw_req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                              len_buf, &len_sz, WINHTTP_NO_HEADER_INDEX)) {
        total_bytes = _wcstoui64(len_buf, nullptr, 10);
    }

    FILE* fp = nullptr;
    _wfopen_s(&fp, tmp_w.c_str(), L"wb");
    if (fp == nullptr) {
        clear_active();
        res.error = "Cannot open temp file for writing";
        return res;
    }

    std::array<char, 65536> buf{};
    std::uint64_t           written   = 0;
    bool                    read_ok   = true;
    auto                    last_prog = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
    constexpr auto          k_prog_interval = std::chrono::milliseconds(40);

    for (;;) {
        if (control.cancel.load(std::memory_order_acquire)) {
            res.cancelled = true;
            read_ok       = false;
            break;
        }
        DWORD avail = 0;
        if (!::WinHttpQueryDataAvailable(raw_req, &avail)) {
            if (control.cancel.load(std::memory_order_acquire)) {
                res.cancelled = true;
            } else {
                res.error = format_win32_error(::GetLastError());
            }
            read_ok = false;
            break;
        }
        if (avail == 0) { break; }
        while (avail > 0) {
            if (control.cancel.load(std::memory_order_acquire)) {
                res.cancelled = true;
                read_ok       = false;
                break;
            }
            const DWORD to_read = (std::min)(avail, static_cast<DWORD>(buf.size()));
            DWORD       got     = 0;
            if (!::WinHttpReadData(raw_req, buf.data(), to_read, &got)) {
                if (control.cancel.load(std::memory_order_acquire)) {
                    res.cancelled = true;
                } else {
                    res.error = format_win32_error(::GetLastError());
                }
                read_ok = false;
                break;
            }
            if (got == 0) {
                avail = 0;
                break;
            }
            if (std::fwrite(buf.data(), 1, got, fp) != got) {
                res.error = "Disk write failed";
                read_ok   = false;
                break;
            }
            written += got;
            avail -= got;
            if (on_progress) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last_prog >= k_prog_interval) {
                    last_prog = now;
                    on_progress(written, total_bytes);
                }
            }
        }
        if (!read_ok) { break; }
    }
    if (read_ok && !res.cancelled && on_progress) {
        on_progress(written, total_bytes);
    }

    std::fclose(fp);
    clear_active();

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
