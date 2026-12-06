#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vrctt::core::text {

[[nodiscard]] std::wstring widen(std::string_view utf8);
[[nodiscard]] std::string  narrow(std::wstring_view wide);

[[nodiscard]] std::string_view trim(std::string_view s) noexcept;
[[nodiscard]] std::string      to_lower_ascii(std::string_view s);
[[nodiscard]] std::string      to_lower_utf8(std::string_view s);
[[nodiscard]] bool             iequals_ascii(std::string_view a, std::string_view b) noexcept;
[[nodiscard]] bool             contains_icase_utf8(std::string_view haystack, std::string_view needle);

// Counts Unicode code points in UTF-8 (for VRChat 144-char chatbox budget).
[[nodiscard]] std::size_t utf8_char_count(std::string_view utf8) noexcept;
// Truncates safely at a UTF-8 codepoint boundary to at most `max_chars` codepoints.
[[nodiscard]] std::string utf8_truncate_chars(std::string_view utf8, std::size_t max_chars);
// Splits text into chunks each <= `max_chars` codepoints, preferring sentence/comma/space boundaries.
[[nodiscard]] std::vector<std::string> split_chatbox_chunks(std::string_view utf8, std::size_t max_chars = 144, std::size_t max_chunks = 3);

// Encodes one Unicode codepoint into UTF-8.
[[nodiscard]] std::string encode_utf8(char32_t cp);
// Validates UTF-8 and drops malformed/truncated byte sequences (e.g. mid-character BPE cutoffs).
[[nodiscard]] std::string sanitize_utf8(std::string_view bytes);

} // namespace vrctt::core::text
