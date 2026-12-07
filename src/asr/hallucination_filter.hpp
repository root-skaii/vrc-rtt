#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace vrctt::asr {

struct FilterDecision {
    bool        keep{};
    std::string cleaned_text;
    std::string reject_reason;
};

enum ScriptBit : unsigned {
    script_none       = 0u,
    script_latin      = 1u << 0,
    script_cyrillic   = 1u << 1,
    script_kana       = 1u << 2,
    script_han        = 1u << 3,
    script_hangul     = 1u << 4,
    script_greek      = 1u << 5,
    script_arabic     = 1u << 6,
    script_devanagari = 1u << 7,
    script_thai       = 1u << 8,
    script_hebrew     = 1u << 9,
};

// Scans UTF-8 text and returns a bitmask of `ScriptBit` flags for detected writing systems.
[[nodiscard]] unsigned detect_utf8_scripts(std::string_view utf8) noexcept;

// Returns true when `text` matches the expected writing system for a locked target `lang_code`
// (or contains no alphabetic script letters). Permits embedded Latin loanwords alongside non-Latin scripts.
[[nodiscard]] bool matches_locked_asr_script(std::string_view text, std::string_view lang_code) noexcept;

// Cleans Whisper output and rejects known silence hallucinations, extreme repetitions, or empty/symbol-only strings.
[[nodiscard]] FilterDecision filter_asr_output(std::string_view                raw_text,
                                               float                           avg_no_speech_prob,
                                               const std::vector<std::string>& blocklist,
                                               float                           avg_logprob = 0.0f);

} // namespace vrctt::asr
