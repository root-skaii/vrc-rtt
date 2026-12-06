#include "core/text.hpp"

#include <windows.h>

#include <algorithm>
#include <array>

namespace vrctt::core::text {

std::wstring widen(std::string_view utf8)
{
    if (utf8.empty()) { return {}; }
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) { return {}; }
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string narrow(std::wstring_view wide)
{
    if (wide.empty()) { return {}; }
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) { return {}; }
    std::string out(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string_view trim(std::string_view s) noexcept
{
    while (!s.empty() && static_cast<unsigned char>(s.front()) <= ' ') { s.remove_prefix(1); }
    while (!s.empty() && static_cast<unsigned char>(s.back()) <= ' ') { s.remove_suffix(1); }
    return s;
}

std::string to_lower_ascii(std::string_view s)
{
    std::string out{s};
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') { c = static_cast<char>(c - 'A' + 'a'); }
    }
    return out;
}

std::string to_lower_utf8(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80u) {
            out.push_back((b0 >= 'A' && b0 <= 'Z') ? static_cast<char>(b0 - 'A' + 'a') : static_cast<char>(b0));
            ++i;
            continue;
        }
        if ((b0 & 0xe0u) == 0xc0u && i + 1 < s.size()) {
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            if ((b1 & 0xc0u) == 0x80u) {
                char32_t cp = (static_cast<char32_t>(b0 & 0x1fu) << 6) | static_cast<char32_t>(b1 & 0x3fu);
                if (cp >= 0x0410u && cp <= 0x042Fu) { cp += 0x20u; }
                else if (cp >= 0x0400u && cp <= 0x040Fu) { cp += 0x50u; }
                else if (cp >= 0x00C0u && cp <= 0x00DEu && cp != 0x00D7u) { cp += 0x20u; }
                out.push_back(static_cast<char>(0xc0u | (cp >> 6)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<char>(b0));
        ++i;
    }
    return out;
}

bool contains_icase_utf8(std::string_view haystack, std::string_view needle)
{
    if (needle.empty() || haystack.size() < needle.size()) { return false; }
    if (haystack.find(needle) != std::string_view::npos) { return true; }
    return to_lower_utf8(haystack).find(to_lower_utf8(needle)) != std::string_view::npos;
}

bool iequals_ascii(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) { return false; }
    for (std::size_t i = 0; i < a.size(); ++i) {
        auto lo = [](char c) -> char { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lo(a[i]) != lo(b[i])) { return false; }
    }
    return true;
}

namespace {

std::size_t utf8_step(std::string_view s, std::size_t pos) noexcept
{
    if (pos >= s.size()) { return s.size(); }
    const auto b = static_cast<unsigned char>(s[pos]);
    std::size_t len = 1;
    if ((b & 0x80u) == 0) { len = 1; }
    else if ((b & 0xe0u) == 0xc0u) { len = 2; }
    else if ((b & 0xf0u) == 0xe0u) { len = 3; }
    else if ((b & 0xf8u) == 0xf0u) { len = 4; }
    return std::min(s.size(), pos + len);
}

} // namespace

std::size_t utf8_char_count(std::string_view utf8) noexcept
{
    std::size_t count = 0;
    std::size_t pos   = 0;
    while (pos < utf8.size()) {
        pos = utf8_step(utf8, pos);
        ++count;
    }
    return count;
}

std::string utf8_truncate_chars(std::string_view utf8, std::size_t max_chars)
{
    std::size_t count = 0;
    std::size_t pos   = 0;
    while (pos < utf8.size() && count < max_chars) {
        pos = utf8_step(utf8, pos);
        ++count;
    }
    return std::string{utf8.substr(0, pos)};
}

std::vector<std::string> split_chatbox_chunks(std::string_view utf8, std::size_t max_chars, std::size_t max_chunks)
{
    utf8 = trim(utf8);
    if (utf8.empty() || max_chars == 0) { return {}; }
    if (utf8_char_count(utf8) <= max_chars) { return {std::string{utf8}}; }

    std::vector<std::string> out;
    const std::size_t        effective_max = max_chars > 7 ? max_chars - 6 : max_chars; // reserve "[1/3] "
    std::string_view         rest          = utf8;

    while (!rest.empty() && out.size() < max_chunks) {
        rest = trim(rest);
        if (rest.empty()) { break; }
        if (utf8_char_count(rest) <= effective_max || out.size() + 1 == max_chunks) {
            std::string piece = utf8_truncate_chars(rest, effective_max);
            if (out.size() + 1 == max_chunks && utf8_char_count(rest) > effective_max && effective_max > 3) {
                piece = utf8_truncate_chars(rest, effective_max - 3) + "...";
            }
            out.push_back(std::move(piece));
            break;
        }

        std::size_t limit_byte   = 0;
        std::size_t count        = 0;
        std::size_t last_break   = 0;
        std::size_t last_punct   = 0;

        while (limit_byte < rest.size() && count < effective_max) {
            const std::size_t next = utf8_step(rest, limit_byte);
            const std::string_view cp = rest.substr(limit_byte, next - limit_byte);
            if (cp == " " || cp == "\n" || cp == "\t") {
                last_break = next;
            } else if (cp == "。" || cp == "！" || cp == "？" || cp == "、" || cp == "." || cp == "!" || cp == "?" || cp == ",") {
                last_punct = next;
            }
            limit_byte = next;
            ++count;
        }

        std::size_t cut = limit_byte;
        if (last_punct > limit_byte / 3) { cut = last_punct; }
        else if (last_break > limit_byte / 3) { cut = last_break; }

        out.emplace_back(trim(rest.substr(0, cut)));
        rest.remove_prefix(cut);
    }

    if (out.size() > 1) {
        const std::size_t total = out.size();
        for (std::size_t i = 0; i < total; ++i) {
            out[i] = "[" + std::to_string(i + 1) + "/" + std::to_string(total) + "] " + out[i];
        }
    }
    return out;
}

std::string encode_utf8(char32_t cp)
{
    std::array<char, 4> buf{};
    std::size_t         n = 0;
    if (cp < 0x80) {
        buf[n++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
        buf[n++] = static_cast<char>(0xc0u | (cp >> 6));
        buf[n++] = static_cast<char>(0x80u | (cp & 0x3fu));
    } else if (cp < 0x10000) {
        buf[n++] = static_cast<char>(0xe0u | (cp >> 12));
        buf[n++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3fu));
        buf[n++] = static_cast<char>(0x80u | (cp & 0x3fu));
    } else {
        buf[n++] = static_cast<char>(0xf0u | (cp >> 18));
        buf[n++] = static_cast<char>(0x80u | ((cp >> 12) & 0x3fu));
        buf[n++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3fu));
        buf[n++] = static_cast<char>(0x80u | (cp & 0x3fu));
    }
    return std::string{buf.data(), n};
}

std::string sanitize_utf8(std::string_view bytes)
{
    std::string out;
    out.reserve(bytes.size());
    const std::size_t n = bytes.size();
    std::size_t       i = 0;
    while (i < n) {
        const auto b0 = static_cast<unsigned char>(bytes[i]);
        if (b0 < 0x80u) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        auto is_cont = [&](std::size_t idx) -> bool {
            return idx < n && (static_cast<unsigned char>(bytes[idx]) & 0xc0u) == 0x80u;
        };
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (is_cont(i + 1)) {
                out.append(bytes.substr(i, 2));
                i += 2;
                continue;
            }
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (is_cont(i + 1) && is_cont(i + 2)) {
                const auto b1 = static_cast<unsigned char>(bytes[i + 1]);
                const bool overlong  = (b0 == 0xE0u && b1 < 0xA0u);
                const bool surrogate = (b0 == 0xEDu && b1 > 0x9Fu);
                if (!overlong && !surrogate) {
                    out.append(bytes.substr(i, 3));
                    i += 3;
                    continue;
                }
            }
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (is_cont(i + 1) && is_cont(i + 2) && is_cont(i + 3)) {
                const auto b1 = static_cast<unsigned char>(bytes[i + 1]);
                const bool overlong = (b0 == 0xF0u && b1 < 0x90u);
                const bool too_high = (b0 == 0xF4u && b1 > 0x8Fu);
                if (!overlong && !too_high) {
                    out.append(bytes.substr(i, 4));
                    i += 4;
                    continue;
                }
            }
        }
        // Skip invalid or truncated lead/continuation byte so nlohmann::json and logs never see malformed UTF-8.
        ++i;
    }
    return out;
}

} // namespace vrctt::core::text
