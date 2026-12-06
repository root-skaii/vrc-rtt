#pragma once

#include <span>
#include <string>
#include <string_view>

namespace vrctt::core {

// Universal language registry - add a single row in `languages.cpp` to support a new language everywhere.
struct LanguageSpec {
    std::string_view code;               // Internal/API code ("ru", "ja", "zh", "zh-tw", ...)
    std::string_view short_code;         // Short uppercase badge ("RU", "JA", "ZH", "TW", ...)
    std::string_view name;               // English name ("Russian", "Japanese", ...)
    std::string_view native_name;        // Native script name ("Русский", "日本語", ...) for UI & search
    std::string_view zh_name;            // Simplified Chinese name ("俄语", "日语", ...) for ZH MT templates
    std::string_view whisper_code;       // Whisper ISO 639-1 code (e.g. "zh" for both zh & zh-tw)
    std::string_view asr_hint;           // Short VRChat domain vocabulary hint for Whisper
    std::string_view recommended_asr_id; // Best lightweight/specialist S2T model ID for this language
    std::string_view sample_phrase;      // Localized greeting for UI test buttons
    bool             needs_romanization{};
};

[[nodiscard]] std::span<const LanguageSpec> supported_languages() noexcept;
[[nodiscard]] const LanguageSpec&           find_language(std::string_view code) noexcept;
[[nodiscard]] int                           find_language_index(std::string_view code) noexcept;

// Recommends the best local GGUF translator ID for a given language pair (e.g. PLaMo 3 when JA is involved).
[[nodiscard]] std::string_view recommended_local_llm_for_pair(std::string_view lang_a,
                                                              std::string_view lang_b) noexcept;

} // namespace vrctt::core
