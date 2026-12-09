#include "core/archive.hpp"

#include "core/http_client.hpp"
#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "core/bzip2/bzlib.h"

extern "C" void bz_internal_error(int errcode)
{
    vrctt::core::log::error("ARCHIVE", "libbz2 internal error {}", errcode);
    std::abort();
}

namespace vrctt::core {

namespace {

bool parse_tar_octal_or_base256(const unsigned char* p, std::size_t n, std::uint64_t& out) noexcept
{
    out = 0;
    if (n == 0) { return false; }
    // GNU/POSIX base-256 extension (high bit set)
    if ((p[0] & 0x80u) != 0u) {
        if ((p[0] & 0x40u) != 0u) { return false; } // negative size not valid
        out = static_cast<std::uint64_t>(p[0] & 0x7Fu);
        for (std::size_t i = 1; i < n; ++i) {
            out = (out << 8u) | static_cast<std::uint64_t>(p[i]);
        }
        return true;
    }

    std::size_t i = 0;
    while (i < n && (p[i] == ' ' || p[i] == '\0')) { ++i; }
    bool any = false;
    while (i < n && p[i] >= '0' && p[i] <= '7') {
        out = (out << 3u) | static_cast<std::uint64_t>(p[i] - '0');
        any = true;
        ++i;
    }
    return any || (out == 0);
}

bool verify_tar_checksum(const unsigned char hdr[512]) noexcept
{
    std::uint64_t stored = 0;
    if (!parse_tar_octal_or_base256(hdr + 148, 8, stored)) { return false; }

    std::uint64_t u_sum = 0;
    std::int64_t  s_sum = 0;
    for (int i = 0; i < 512; ++i) {
        const unsigned char b = (i >= 148 && i < 156) ? static_cast<unsigned char>(' ') : hdr[i];
        u_sum += static_cast<std::uint64_t>(b);
        s_sum += static_cast<std::int64_t>(static_cast<signed char>(b));
    }
    return stored == u_sum || (s_sum >= 0 && stored == static_cast<std::uint64_t>(s_sum));
}

bool is_all_zero_block(const unsigned char blk[512]) noexcept
{
    for (int i = 0; i < 512; ++i) {
        if (blk[i] != 0) { return false; }
    }
    return true;
}

std::string read_cstr_field(const unsigned char* p, std::size_t max_len)
{
    std::size_t len = 0;
    while (len < max_len && p[len] != '\0') { ++len; }
    return std::string(reinterpret_cast<const char*>(p), len);
}

// Validates and joins a tar member path against `dest_root`, rejecting absolute paths and `..` traversal.
bool safe_join_tar_path(const std::filesystem::path& dest_root,
                        std::string_view             raw_name,
                        std::filesystem::path&       out_path)
{
    std::string norm{raw_name};
    for (char& c : norm) {
        if (c == '\\') { c = '/'; }
    }
    while (norm.starts_with("./")) { norm.erase(0, 2); }
    while (!norm.empty() && norm.front() == '/') { norm.erase(0, 1); }
    while (!norm.empty() && norm.back() == '/') { norm.pop_back(); }
    if (norm.empty()) { return false; }
    if (norm.size() >= 2 && norm[1] == ':') { return false; } // Reject Windows drive-letter paths

    std::filesystem::path rel;
    std::size_t           pos = 0;
    while (pos <= norm.size()) {
        const std::size_t slash = norm.find('/', pos);
        const std::string_view part = (slash == std::string::npos)
            ? std::string_view{norm}.substr(pos)
            : std::string_view{norm}.substr(pos, slash - pos);
        if (part == "..") { return false; }
        if (!part.empty() && part != ".") {
            rel /= std::filesystem::path(text::widen(part));
        }
        if (slash == std::string::npos) { break; }
        pos = slash + 1;
    }
    if (rel.empty()) { return false; }
    out_path = dest_root / rel;
    return true;
}

std::string parse_pax_path_override(std::string_view pax_payload)
{
    // PAX extended header format: "<length> <key>=<value>\n"
    std::size_t pos = 0;
    while (pos < pax_payload.size()) {
        const std::size_t sp = pax_payload.find(' ', pos);
        if (sp == std::string_view::npos) { break; }
        std::size_t rec_len = 0;
        for (std::size_t i = pos; i < sp; ++i) {
            if (pax_payload[i] < '0' || pax_payload[i] > '9') { return {}; }
            rec_len = rec_len * 10u + static_cast<std::size_t>(pax_payload[i] - '0');
        }
        if (rec_len == 0 || pos + rec_len > pax_payload.size()) { break; }
        std::string_view kv = pax_payload.substr(sp + 1, (pos + rec_len) - (sp + 1));
        if (!kv.empty() && kv.back() == '\n') { kv.remove_suffix(1); }
        if (kv.starts_with("path=")) {
            return std::string{kv.substr(5)};
        }
        pos += rec_len;
    }
    return {};
}

class TarStreamExtractor {
public:
    explicit TarStreamExtractor(std::filesystem::path dest_root) : dest_root_{std::move(dest_root)} {}

    bool feed(const unsigned char* data, std::size_t len, std::string& err)
    {
        std::size_t off = 0;
        while (off < len) {
            if (state_ == State::header) {
                const std::size_t need = 512u - hdr_fill_;
                const std::size_t take = (std::min)(need, len - off);
                std::memcpy(hdr_ + hdr_fill_, data + off, take);
                hdr_fill_ += take;
                off += take;
                if (hdr_fill_ == 512u) {
                    hdr_fill_ = 0;
                    if (!process_header(err)) { return false; }
                }
            } else if (state_ == State::payload) {
                const std::size_t take = static_cast<std::size_t>(
                    (std::min<std::uint64_t>)(remaining_, static_cast<std::uint64_t>(len - off)));
                if (take > 0) {
                    if (capture_meta_) {
                        meta_buf_.append(reinterpret_cast<const char*>(data + off), take);
                    } else if (cur_file_.is_open()) {
                        cur_file_.write(reinterpret_cast<const char*>(data + off), static_cast<std::streamsize>(take));
                        if (!cur_file_) {
                            err = "Failed writing extracted file: " + text::narrow(cur_path_.wstring());
                            return false;
                        }
                    }
                    remaining_ -= take;
                    off += take;
                }
                if (remaining_ == 0) {
                    finish_payload();
                    state_ = (pad_remaining_ > 0) ? State::padding : State::header;
                }
            } else if (state_ == State::padding) {
                const std::size_t take = static_cast<std::size_t>(
                    (std::min<std::uint64_t>)(pad_remaining_, static_cast<std::uint64_t>(len - off)));
                pad_remaining_ -= take;
                off += take;
                if (pad_remaining_ == 0) {
                    state_ = State::header;
                }
            } else {
                // State::done (after EOF zero blocks)
                return true;
            }
        }
        return true;
    }

    bool finalize(std::string& err)
    {
        if (cur_file_.is_open()) { cur_file_.close(); }
        if (state_ == State::payload || hdr_fill_ != 0) {
            err = "Truncated tar archive stream";
            return false;
        }
        return true;
    }

    [[nodiscard]] std::size_t files_extracted() const noexcept { return files_extracted_; }

private:
    enum class State { header, payload, padding, done };

    bool process_header(std::string& err)
    {
        if (is_all_zero_block(hdr_)) {
            ++zero_blocks_;
            if (zero_blocks_ >= 2) { state_ = State::done; }
            return true;
        }
        zero_blocks_ = 0;

        if (!verify_tar_checksum(hdr_)) {
            err = "Invalid tar header checksum";
            return false;
        }

        std::uint64_t fsize = 0;
        if (!parse_tar_octal_or_base256(hdr_ + 124, 12, fsize)) {
            err = "Invalid tar entry size field";
            return false;
        }

        const unsigned char typeflag = hdr_[156];
        std::string         name     = read_cstr_field(hdr_, 100);
        const std::string   prefix   = read_cstr_field(hdr_ + 345, 155);
        if (!prefix.empty()) {
            name = prefix + "/" + name;
        }

        pad_remaining_ = (512u - (fsize % 512u)) % 512u;
        remaining_     = fsize;
        capture_meta_  = false;
        meta_kind_     = 0;
        meta_buf_.clear();

        // GNU LongName ('L') or PAX extended header ('x')
        if (typeflag == 'L' || typeflag == 'x') {
            if (fsize > 1024u * 1024u) {
                err = "Tar metadata header exceeds 1 MiB limit";
                return false;
            }
            capture_meta_ = true;
            meta_kind_    = static_cast<char>(typeflag);
            meta_buf_.reserve(static_cast<std::size_t>(fsize));
            state_ = (fsize > 0) ? State::payload : State::header;
            return true;
        }
        // Global PAX header ('g') or GNU LongLink ('K'): skip payload safely
        if (typeflag == 'g' || typeflag == 'K') {
            state_ = (fsize > 0) ? State::payload : State::header;
            return true;
        }

        // Apply pending PAX / GNU LongName override (PAX takes precedence over GNU if both exist)
        if (!next_pax_path_.empty()) {
            name = std::move(next_pax_path_);
            next_pax_path_.clear();
            next_gnu_path_.clear();
        } else if (!next_gnu_path_.empty()) {
            name = std::move(next_gnu_path_);
            next_gnu_path_.clear();
        }

        const bool is_dir  = (typeflag == '5') || (!name.empty() && name.back() == '/');
        const bool is_file = (typeflag == '0' || typeflag == '\0' || typeflag == '7');

        std::filesystem::path target;
        const bool            path_ok = safe_join_tar_path(dest_root_, name, target);
        if (is_dir) {
            if (path_ok) {
                std::error_code ec;
                std::filesystem::create_directories(target, ec);
            }
            state_ = (fsize > 0) ? State::payload : State::header;
            return true;
        }

        if (is_file && path_ok) {
            std::error_code ec;
            std::filesystem::create_directories(target.parent_path(), ec);
            cur_path_ = target;
            cur_file_.open(target, std::ios::binary | std::ios::trunc);
            if (!cur_file_.is_open()) {
                err = "Cannot create extracted file: " + text::narrow(target.wstring());
                return false;
            }
            ++files_extracted_;
            if (fsize == 0) {
                cur_file_.close();
                state_ = State::header;
            } else {
                state_ = State::payload;
            }
            return true;
        }

        // Non-regular entries (symlinks, hardlinks, FIFOs, etc.) or root "." entry: skip payload safely
        state_ = (fsize > 0) ? State::payload : State::header;
        return true;
    }

    void finish_payload()
    {
        if (capture_meta_) {
            if (meta_kind_ == 'L') {
                while (!meta_buf_.empty() && meta_buf_.back() == '\0') { meta_buf_.pop_back(); }
                next_gnu_path_ = std::move(meta_buf_);
            } else if (meta_kind_ == 'x') {
                const std::string p = parse_pax_path_override(meta_buf_);
                if (!p.empty()) { next_pax_path_ = p; }
            }
            meta_buf_.clear();
            capture_meta_ = false;
            meta_kind_    = 0;
        } else if (cur_file_.is_open()) {
            cur_file_.close();
        }
    }

    std::filesystem::path dest_root_;
    State                 state_{State::header};
    unsigned char         hdr_[512]{};
    std::size_t           hdr_fill_{0};
    int                   zero_blocks_{0};
    std::uint64_t         remaining_{0};
    std::uint64_t         pad_remaining_{0};

    bool                  capture_meta_{false};
    char                  meta_kind_{0};
    std::string           meta_buf_;
    std::string           next_gnu_path_;
    std::string           next_pax_path_;

    std::filesystem::path cur_path_;
    std::ofstream         cur_file_;
    std::size_t           files_extracted_{0};
};

bool extract_with_windows_tar(std::string_view archive_path,
                              std::string_view dest_dir,
                              std::string*     err_out)
{
    (void)paths::ensure_dir(dest_dir);
    const std::wstring cmd = std::format(L"tar.exe -xf \"{}\" -C \"{}\"",
                                         text::widen(archive_path), text::widen(dest_dir));
    std::wstring       mut = cmd;

    STARTUPINFOW        si{};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        if (err_out) { *err_out = "Failed to launch tar.exe (code " + std::to_string(::GetLastError()) + ")"; }
        return false;
    }
    ::WaitForSingleObject(pi.hProcess, 180000);
    DWORD exit_code = 1;
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (exit_code != 0) {
        if (err_out) { *err_out = "tar.exe exited with code " + std::to_string(exit_code); }
        return false;
    }
    return true;
}

bool extract_with_7z(std::string_view archive_path,
                     std::string_view dest_dir,
                     std::string*     err_out)
{
    (void)paths::ensure_dir(dest_dir);

    auto env_dir = [](const wchar_t* name) -> std::filesystem::path {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = ::GetEnvironmentVariableW(name, buf, MAX_PATH);
        return (n > 0 && n < MAX_PATH) ? std::filesystem::path{buf} : std::filesystem::path{};
    };

    std::filesystem::path exe_path;
    std::error_code       ec;
    const std::filesystem::path cached_7zr =
        std::filesystem::path{text::widen(paths::join(paths::models_dir(), "tools"))} / L"7zr.exe";

    const std::filesystem::path candidates[] = {
        env_dir(L"ProgramFiles") / L"7-Zip" / L"7z.exe",
        env_dir(L"ProgramFiles(x86)") / L"7-Zip" / L"7z.exe",
        cached_7zr,
    };
    for (const auto& c : candidates) {
        if (!c.empty() && std::filesystem::is_regular_file(c, ec) && std::filesystem::file_size(c, ec) > 0) {
            exe_path = c;
            break;
        }
    }

    if (exe_path.empty()) {
        (void)paths::ensure_dir(text::narrow(cached_7zr.parent_path().wstring()));
        CancelableDownload ctrl{};
        log::info("ARCHIVE", "Downloading standalone 7zr.exe (~600 KB) to extract .7z archive...");
        const auto dr = http_download_file(
            "https://www.7-zip.org/a/7zr.exe",
            text::narrow(cached_7zr.wstring()),
            {}, ctrl, 30000);
        if (!dr.ok || !std::filesystem::is_regular_file(cached_7zr, ec)) {
            if (err_out) {
                *err_out = "Could not obtain 7zr.exe to extract .7z archive" +
                           (dr.error.empty() ? std::string{} : (": " + dr.error));
            }
            return false;
        }
        exe_path = cached_7zr;
    }

    const std::wstring cmd = std::format(L"\"{}\" x -y \"{}\" \"-o{}\"",
                                         exe_path.wstring(),
                                         text::widen(archive_path),
                                         text::widen(dest_dir));
    std::wstring mut = cmd;

    STARTUPINFOW si{};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        if (err_out) { *err_out = "Failed to launch 7z extractor (code " + std::to_string(::GetLastError()) + ")"; }
        return false;
    }
    ::WaitForSingleObject(pi.hProcess, 1200000);
    DWORD exit_code = 1;
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (exit_code != 0) {
        if (err_out) { *err_out = "7z extractor exited with code " + std::to_string(exit_code); }
        return false;
    }
    return true;
}

} // namespace

bool extract_tar_bz2(std::string_view archive_path,
                     std::string_view dest_dir,
                     std::string*     err_out)
{
    (void)paths::ensure_dir(dest_dir);

    std::ifstream in(std::filesystem::path{text::widen(archive_path)}, std::ios::binary);
    if (!in.is_open()) {
        if (err_out) { *err_out = "Cannot open archive: " + std::string{archive_path}; }
        return false;
    }

    bz_stream strm{};
    if (BZ2_bzDecompressInit(&strm, 0, 0) != BZ_OK) {
        if (err_out) { *err_out = "BZ2_bzDecompressInit failed"; }
        return false;
    }

    struct BzGuard {
        bz_stream& s;
        ~BzGuard() { BZ2_bzDecompressEnd(&s); }
    } guard{strm};

    TarStreamExtractor         tar{std::filesystem::path{text::widen(dest_dir)}};
    std::vector<char>          in_buf(64u * 1024u);
    std::vector<unsigned char> out_buf(256u * 1024u);
    std::string                tar_err;

    bool eof_in = false;
    for (;;) {
        if (strm.avail_in == 0 && !eof_in) {
            in.read(in_buf.data(), static_cast<std::streamsize>(in_buf.size()));
            const std::streamsize got = in.gcount();
            if (got <= 0) {
                eof_in = true;
            } else {
                strm.next_in  = in_buf.data();
                strm.avail_in = static_cast<unsigned int>(got);
            }
        }

        strm.next_out  = reinterpret_cast<char*>(out_buf.data());
        strm.avail_out = static_cast<unsigned int>(out_buf.size());

        const int ret = BZ2_bzDecompress(&strm);
        const std::size_t produced = out_buf.size() - static_cast<std::size_t>(strm.avail_out);
        if (produced > 0) {
            if (!tar.feed(out_buf.data(), produced, tar_err)) {
                if (err_out) { *err_out = tar_err; }
                return false;
            }
        }

        if (ret == BZ_STREAM_END) {
            // Support multi-stream .bz2 archives (e.g. pbzip2 / lbzip2) cleanly.
            bool more_data = (strm.avail_in > 0);
            if (!more_data && !eof_in) {
                in.read(in_buf.data(), static_cast<std::streamsize>(in_buf.size()));
                const std::streamsize got = in.gcount();
                if (got > 0) {
                    strm.next_in  = in_buf.data();
                    strm.avail_in = static_cast<unsigned int>(got);
                    more_data     = true;
                } else {
                    eof_in = true;
                }
            }
            if (!more_data) { break; }

            char*        rem_ptr = strm.next_in;
            unsigned int rem_len = strm.avail_in;
            BZ2_bzDecompressEnd(&strm);
            std::memset(&strm, 0, sizeof(strm));
            if (BZ2_bzDecompressInit(&strm, 0, 0) != BZ_OK) {
                if (err_out) { *err_out = "BZ2_bzDecompressInit failed on concatenated stream"; }
                return false;
            }
            strm.next_in  = rem_ptr;
            strm.avail_in = rem_len;
            continue;
        }

        if (ret != BZ_OK) {
            if (err_out) { *err_out = "bzip2 decompression error (" + std::to_string(ret) + ")"; }
            return false;
        }
        if (eof_in && strm.avail_in == 0 && produced == 0) {
            if (err_out) { *err_out = "Unexpected end of bzip2 stream"; }
            return false;
        }
    }

    if (!tar.finalize(tar_err)) {
        if (err_out) { *err_out = tar_err; }
        return false;
    }
    if (tar.files_extracted() == 0) {
        if (err_out) { *err_out = "Archive contained no extractable files"; }
        return false;
    }
    return true;
}

bool extract_archive(std::string_view archive_path,
                     std::string_view dest_dir,
                     std::string*     err_out)
{
    const std::string lo = text::to_lower_ascii(archive_path);
    if (lo.ends_with(".tar.bz2") || lo.ends_with(".tbz2") || lo.ends_with(".tbz")) {
        return extract_tar_bz2(archive_path, dest_dir, err_out);
    }
    if (lo.ends_with(".7z") || lo.ends_with(".7z.001")) {
        return extract_with_7z(archive_path, dest_dir, err_out);
    }
    return extract_with_windows_tar(archive_path, dest_dir, err_out);
}

} // namespace vrctt::core
