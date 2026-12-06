#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace vrctt::core {

struct GlossaryEntry {
    std::string src_lang;           // ISO 639-1 ("ru", "ja", ...) or "" = any language
    std::string dst_lang;           // ISO 639-1 ("ja", "ru", ...) or "" = any language
    std::string source;             // Source term (comma/semicolon aliases allowed for S2T normalization)
    std::string target;             // Preferred translation or normalized text
    bool        bidi{false};        // Applies in both directions (ignored when asr_replace is true)
    bool        asr_replace{false}; // Normalize recognized speech variants -> target before translation
    bool        enabled{true};

    // First alias from `source` (before any comma/semicolon).
    [[nodiscard]] std::string_view primary_source() const noexcept;

    // Populates `out_src` and `out_dst` when this entry applies to `src_code -> dst_code`.
    [[nodiscard]] bool matches_direction(std::string_view  src_code,
                                         std::string_view  dst_code,
                                         std::string_view& out_src,
                                         std::string_view& out_dst) const noexcept;

    // Same as `matches_direction`, plus checks that `out_src` (or its Russian stem) appears in `folded_text`.
    [[nodiscard]] bool matches_in_text(std::string_view  folded_text,
                                       std::string_view  src_code,
                                       std::string_view  dst_code,
                                       std::string_view& out_src,
                                       std::string_view& out_dst) const;

    // True when this entry belongs to the active language pair (including wildcard rules).
    [[nodiscard]] bool matches_pair_filter(std::string_view my_code,
                                           std::string_view tgt_code) const noexcept;
};

class Glossary {
public:
    Glossary() = default;
    Glossary(const Glossary& other);
    Glossary& operator=(const Glossary& other);
    Glossary(Glossary&& other) noexcept;
    Glossary& operator=(Glossary&& other) noexcept;

    static Glossary defaults();

    [[nodiscard]] std::unique_lock<std::mutex> lock() const { return std::unique_lock<std::mutex>{mu_}; }
    [[nodiscard]] Glossary                     snapshot() const { return *this; }

    bool load(std::string_view path);
    bool save(std::string_view path) const;

    std::vector<GlossaryEntry> entries;
    std::vector<std::string>   blocked_hallucinations;

private:
    mutable std::mutex mu_;
};

// Folds ASCII and Cyrillic uppercase (including Ё/ё -> е) while preserving UTF-8 byte lengths.
[[nodiscard]] std::string fold_utf8_case_same_len(std::string_view utf8);

// Applies enabled `asr_replace` glossary entries for `src_lang` to normalize S2T variants before translation.
[[nodiscard]] std::string normalize_asr_text(std::string_view text,
                                             std::string_view src_lang,
                                             const Glossary&  glossary);

} // namespace vrctt::core
