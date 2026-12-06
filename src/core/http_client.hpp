#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vrctt::core {

struct HttpResponse {
    int         status_code{};
    std::string body;
    std::string error;
    [[nodiscard]] bool ok() const noexcept { return error.empty() && status_code >= 200 && status_code < 300; }
};

struct SseResult {
    int         status_code{};
    std::string raw_error_body;
    std::string error;
    bool        cancelled{};
    [[nodiscard]] bool ok() const noexcept { return !cancelled && error.empty() && status_code >= 200 && status_code < 300; }
};

struct DownloadResult {
    bool          ok{};
    bool          cancelled{};
    int           status_code{};
    std::uint64_t bytes_written{};
    std::string   error;
};

// Simple GET returning UTF-8 text (follows redirects, reuses keep-alive connections).
[[nodiscard]] HttpResponse http_get(std::string_view url,
                                    std::string_view user_agent = "VRC-RTT/0.1",
                                    int              timeout_ms = 10000);

// Authenticated / custom-header GET returning UTF-8 text (reuses keep-alive connections).
[[nodiscard]] HttpResponse http_get_headers(std::string_view url,
                                            const std::vector<std::pair<std::string, std::string>>& headers,
                                            std::string_view user_agent = "VRC-RTT/0.1",
                                            int              timeout_ms = 10000);

// Synchronous JSON POST (returns full body).
[[nodiscard]] HttpResponse http_post_json(std::string_view url,
                                          std::string_view json_body,
                                          const std::vector<std::pair<std::string, std::string>>& headers = {},
                                          int              timeout_ms = 10000);

// Streaming SSE POST for /chat/completions. Calls `on_data_line(payload)` for each `data: ...` payload.
// If the server returns non-SSE JSON (e.g., error or non-streaming), stores it in `raw_error_body` or fires `on_non_sse_json`.
[[nodiscard]] SseResult http_post_sse(std::string_view url,
                                      std::string_view json_body,
                                      const std::vector<std::pair<std::string, std::string>>& headers,
                                      const std::function<bool(std::string_view data_line)>& on_data_line,
                                      const std::function<void(std::string_view full_body)>& on_non_sse_body,
                                      std::atomic<bool>* cancel_flag,
                                      int                timeout_ms = 8000);

// Downloads `url` to `dest_path` safely via `<dest_path>.tmp`.
// Calls `on_progress(downloaded, total_or_0)` frequently; if `*cancel_flag` turns true, aborts immediately and deletes `.tmp`.
// `active_handle_out` (optional) receives the live HINTERNET pointer under lock so caller can force-abort a blocked socket.
struct CancelableDownload {
    std::atomic<bool> cancel{false};
    void*             active_request{nullptr};
    void              request_cancel() noexcept;
};

[[nodiscard]] DownloadResult http_download_file(std::string_view url,
                                                std::string_view dest_path,
                                                const std::function<void(std::uint64_t done, std::uint64_t total)>& on_progress,
                                                CancelableDownload& control,
                                                int                 timeout_ms = 20000);

[[nodiscard]] std::string sha256_file_hex(std::string_view path);

} // namespace vrctt::core
