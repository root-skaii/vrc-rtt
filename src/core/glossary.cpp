#include "core/glossary.hpp"

#include "core/json.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>

namespace vrctt::core {

namespace {

bool is_sep(char c) noexcept
{
    return c == ',' || c == ';';
}

bool is_ascii_word(unsigned char c) noexcept
{
    return std::isalnum(c) != 0 || c == '_';
}

bool is_cyrillic_2byte(unsigned char b0, unsigned char b1) noexcept
{
    return (b0 == 0xd0u && b1 >= 0x80u && b1 <= 0xbfu) ||
           (b0 == 0xd1u && b1 >= 0x80u && b1 <= 0x9fu);
}

bool is_word_before(std::string_view s, std::size_t pos) noexcept
{
    if (pos == 0) { return false; }
    const auto b_prev = static_cast<unsigned char>(s[pos - 1]);
    if (b_prev < 0x80u) { return is_ascii_word(b_prev); }
    if (pos >= 2) {
        const auto b0 = static_cast<unsigned char>(s[pos - 2]);
        if (is_cyrillic_2byte(b0, b_prev)) { return true; }
    }
    if (pos >= 3) {
        const auto b0 = static_cast<unsigned char>(s[pos - 3]);
        if (b0 >= 0xe3u && b0 <= 0xe9u) { return true; }
    }
    return false;
}

bool is_word_at(std::string_view s, std::size_t pos, std::size_t* cp_len_out = nullptr) noexcept
{
    if (pos >= s.size()) {
        if (cp_len_out) { *cp_len_out = 0; }
        return false;
    }
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80u) {
        if (cp_len_out) { *cp_len_out = 1; }
        return is_ascii_word(b0);
    }
    if ((b0 & 0xe0u) == 0xc0u && pos + 1 < s.size()) {
        if (cp_len_out) { *cp_len_out = 2; }
        return is_cyrillic_2byte(b0, static_cast<unsigned char>(s[pos + 1]));
    }
    if ((b0 & 0xf0u) == 0xe0u && pos + 2 < s.size()) {
        if (cp_len_out) { *cp_len_out = 3; }
        return b0 >= 0xe3u && b0 <= 0xe9u;
    }
    if ((b0 & 0xf8u) == 0xf0u && pos + 3 < s.size()) {
        if (cp_len_out) { *cp_len_out = 4; }
        return false;
    }
    if (cp_len_out) { *cp_len_out = 1; }
    return false;
}

std::size_t utf8_cp_len(std::string_view s, std::size_t pos) noexcept
{
    if (pos >= s.size()) { return 0; }
    const auto b = static_cast<unsigned char>(s[pos]);
    if (b < 0x80u) { return 1; }
    if ((b & 0xe0u) == 0xc0u) { return std::min<std::size_t>(2, s.size() - pos); }
    if ((b & 0xf0u) == 0xe0u) { return std::min<std::size_t>(3, s.size() - pos); }
    if ((b & 0xf8u) == 0xf0u) { return std::min<std::size_t>(4, s.size() - pos); }
    return 1;
}

bool is_cyrillic_stem(std::string_view folded_alias) noexcept
{
    if (folded_alias.size() < 8) { return false; } // >= 4 Cyrillic chars (8 bytes)
    std::size_t cyr_count = 0;
    for (std::size_t i = 0; i < folded_alias.size();) {
        const auto b0 = static_cast<unsigned char>(folded_alias[i]);
        if ((b0 == 0xd0u || b0 == 0xd1u) && i + 1 < folded_alias.size() &&
            is_cyrillic_2byte(b0, static_cast<unsigned char>(folded_alias[i + 1]))) {
            ++cyr_count;
            i += 2;
        } else {
            return false;
        }
    }
    return cyr_count >= 4;
}

bool ends_with_russian_vowel(std::string_view folded_cyr) noexcept
{
    if (folded_cyr.size() < 2) { return false; }
    const auto b0 = static_cast<unsigned char>(folded_cyr[folded_cyr.size() - 2]);
    const auto b1 = static_cast<unsigned char>(folded_cyr[folded_cyr.size() - 1]);
    if (b0 == 0xd0u) {
        return b1 == 0xb0u || b1 == 0xb5u || b1 == 0xb8u || b1 == 0xbeu; // а, е, и, о
    }
    if (b0 == 0xd1u) {
        return b1 == 0x83u || b1 == 0x8bu || b1 == 0x8du || b1 == 0x8eu || b1 == 0x8fu; // у, ы, э, ю, я
    }
    return false;
}

std::size_t cyrillic_letter_count(std::string_view folded) noexcept
{
    std::size_t count = 0;
    for (std::size_t i = 0; i < folded.size();) {
        const auto b0 = static_cast<unsigned char>(folded[i]);
        if ((b0 == 0xd0u || b0 == 0xd1u) && i + 1 < folded.size() &&
            is_cyrillic_2byte(b0, static_cast<unsigned char>(folded[i + 1]))) {
            ++count;
            i += 2;
        } else {
            return 0;
        }
    }
    return count;
}

bool has_cjk_or_kana(std::string_view s) noexcept
{
    for (std::size_t i = 0; i + 2 < s.size(); ++i) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 >= 0xe3u && b0 <= 0xe9u) { return true; }
    }
    return false;
}

std::size_t match_russian_noun_ending(std::string_view folded, std::size_t pos) noexcept
{
    static constexpr std::string_view k_endings[] = {
        "ами", "ями", "ом", "ем", "ой", "ей", "ов", "ев", "ам", "ям", "ах", "ях", "а", "у", "е", "ы", "и", "о",
    };
    for (const auto end : k_endings) {
        if (pos + end.size() <= folded.size() && folded.compare(pos, end.size(), end) == 0) {
            if (!is_word_at(folded, pos + end.size())) {
                return end.size();
            }
        }
    }
    return 0;
}

void split_aliases(std::string_view src, std::vector<std::string_view>& out)
{
    out.clear();
    std::size_t start = 0;
    while (start < src.size()) {
        std::size_t sep = start;
        while (sep < src.size() && !is_sep(src[sep])) { ++sep; }
        const std::string_view tok = text::trim(src.substr(start, sep - start));
        if (!tok.empty()) { out.push_back(tok); }
        start = sep + 1;
    }
}

GlossaryEntry default_vrchat_asr_rule()
{
    return {
        "ru",
        "",
        "ВРЧат, ВРЧ-пара, ВРЧ-то, ВРЧ-а, ВРЧ-, виарчат, вярчат, вырчат, в арчат, виар чат, виачат, в р чат",
        "VRChat",
        false,
        true,
        true,
    };
}

GlossaryEntry default_vr_asr_rule()
{
    return {
        "ru",
        "",
        "виар, ви ар, виаре, виаром, виара, виару",
        "VR",
        false,
        true,
        true,
    };
}

} // namespace

std::string_view GlossaryEntry::primary_source() const noexcept
{
    std::size_t sep = 0;
    while (sep < source.size() && !is_sep(source[sep])) { ++sep; }
    const std::string_view first = text::trim(std::string_view{source}.substr(0, sep));
    return first.empty() ? text::trim(source) : first;
}

bool GlossaryEntry::matches_direction(std::string_view  src_code,
                                      std::string_view  dst_code,
                                      std::string_view& out_src,
                                      std::string_view& out_dst) const noexcept
{
    if (!enabled || source.empty() || target.empty()) { return false; }

    const std::string_view p = primary_source();
    if (p.empty()) { return false; }

    if ((src_lang.empty() || src_lang == src_code) &&
        (dst_lang.empty() || dst_lang == dst_code)) {
        if (asr_replace && p.back() == '-') { return false; }
        out_src = p;
        out_dst = text::trim(target);
        return !out_dst.empty();
    }

    if (bidi && !asr_replace &&
        (dst_lang.empty() || dst_lang == src_code) &&
        (src_lang.empty() || src_lang == dst_code)) {
        out_src = text::trim(target);
        out_dst = p;
        return !out_src.empty();
    }
    return false;
}

bool GlossaryEntry::matches_in_text(std::string_view  folded_text,
                                    std::string_view  src_code,
                                    std::string_view  dst_code,
                                    std::string_view& out_src,
                                    std::string_view& out_dst) const
{
    if (!matches_direction(src_code, dst_code, out_src, out_dst)) { return false; }
    if (folded_text.empty()) { return false; }

    const std::string f_src = fold_utf8_case_same_len(out_src);
    if (f_src.empty()) { return false; }

    if (has_cjk_or_kana(f_src)) {
        return folded_text.find(f_src) != std::string_view::npos;
    }

    const std::size_t cyr_n = cyrillic_letter_count(f_src);
    if (cyr_n >= 3) {
        std::string_view stem{f_src};
        if (cyr_n >= 4 && ends_with_russian_vowel(stem)) {
            stem.remove_suffix(2);
        }
        std::size_t pos = folded_text.find(stem);
        while (pos != std::string_view::npos) {
            if (!is_word_before(folded_text, pos)) {
                const std::size_t end_pos = pos + stem.size();
                if (!is_word_at(folded_text, end_pos) || match_russian_noun_ending(folded_text, end_pos) > 0) {
                    return true;
                }
            }
            pos = folded_text.find(stem, pos + 1);
        }
        return false;
    }

    std::size_t pos = folded_text.find(f_src);
    while (pos != std::string_view::npos) {
        if (!is_word_before(folded_text, pos) && !is_word_at(folded_text, pos + f_src.size())) {
            return true;
        }
        pos = folded_text.find(f_src, pos + 1);
    }
    return false;
}

bool GlossaryEntry::matches_pair_filter(std::string_view my_code,
                                        std::string_view tgt_code) const noexcept
{
    if (asr_replace) {
        return src_lang.empty() || src_lang == my_code || src_lang == tgt_code;
    }
    const bool src_ok = src_lang.empty() || src_lang == my_code || src_lang == tgt_code;
    const bool dst_ok = dst_lang.empty() || dst_lang == my_code || dst_lang == tgt_code;
    return src_ok && dst_ok;
}

Glossary::Glossary(const Glossary& other)
{
    const std::lock_guard lk{other.mu_};
    entries                = other.entries;
    blocked_hallucinations = other.blocked_hallucinations;
}

Glossary& Glossary::operator=(const Glossary& other)
{
    if (this != &other) {
        std::scoped_lock lk{mu_, other.mu_};
        entries                = other.entries;
        blocked_hallucinations = other.blocked_hallucinations;
    }
    return *this;
}

Glossary::Glossary(Glossary&& other) noexcept
{
    const std::lock_guard lk{other.mu_};
    entries                = std::move(other.entries);
    blocked_hallucinations = std::move(other.blocked_hallucinations);
}

Glossary& Glossary::operator=(Glossary&& other) noexcept
{
    if (this != &other) {
        std::scoped_lock lk{mu_, other.mu_};
        entries                = std::move(other.entries);
        blocked_hallucinations = std::move(other.blocked_hallucinations);
    }
    return *this;
}

Glossary Glossary::defaults()
{
    Glossary g;
    g.entries = {
        default_vrchat_asr_rule(),
        default_vr_asr_rule(),
        {"ru", "",   "фулл трек, фул трек, фултрек, фулл-трек", "фуллтрек", false, true, true},
        {"ru", "ja", "вайб",     "雰囲気",       false, false, true},
        {"ru", "ja", "мут",      "ミュート",     false, false, true},
        {"ru", "ja", "окно",     "窓",           false, false, true},
        {"ru", "ja", "фуллтрек", "フルトラ",     true,  false, true},
        {"ja", "ru", "お砂糖",   "VR-пара",      false, false, true},
        {"ja", "ru", "お塩",     "расставание (в VRC)", false, false, true},
        {"ja", "ru", "無言勢",   "без микро",    false, false, true},
        {"ja", "ru", "てぇてぇ", "милота",       false, false, true},
        {"ja", "ru", "寝落ち",   "уснуть в VR",  false, false, true},
        {"ja", "ru", "V睡",      "сон в VR",     false, false, true},
        {"ja", "ru", "改変",     "кастом аватара", false, false, true},
        {"ja", "ru", "デスクトップ勢", "игрок без VR", false, false, true},
        {"ja", "ru", "ボイチェン", "войсченджер", false, false, true},
        {"ja", "ru", "フレプラ", "Friends+",     false, false, true},
    };
    g.blocked_hallucinations = {
        "ご視聴ありがとうございました",
        "ご視聴ありがとうございます",
        "チャンネル登録",
        "高評価よろしく",
        "最後までご覧いただき",
        "字幕:",
        "お疲れ様でした",
        "Редактор субтитров",
        "Субтитры сделал",
        "Продолжение следует",
        "Подписывайтесь на канал",
        "Спасибо за просмотр",
        "Thank you for watching",
        "Thanks for watching",
    };
    return g;
}

bool Glossary::load(std::string_view path)
{
    FILE* f = nullptr;
    _wfopen_s(&f, text::widen(path).c_str(), L"rb");
    if (f == nullptr) { return false; }
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string raw;
    if (sz > 0 && sz < 4 * 1024 * 1024) {
        raw.resize(static_cast<std::size_t>(sz));
        const std::size_t n = std::fread(raw.data(), 1, raw.size(), f);
        raw.resize(n);
    }
    std::fclose(f);

    auto j = Json::parse(raw);
    if (!j || !j->is_object()) { return false; }

    std::vector<GlossaryEntry> loaded_entries;
    std::vector<std::string>   loaded_blocks = blocked_hallucinations;
    bool                       migrated_legacy = false;

    if (const auto* arr = j->find("entries"); arr != nullptr && arr->is_array()) {
        for (const auto& item : *arr->as_array()) {
            if (!item.is_object()) { continue; }
            GlossaryEntry e;
            if (item.find("source") != nullptr || item.find("target") != nullptr) {
                if (const auto* v = item.find("src_lang"))    { e.src_lang    = std::string{v->as_string()}; }
                if (const auto* v = item.find("dst_lang"))    { e.dst_lang    = std::string{v->as_string()}; }
                if (const auto* v = item.find("source"))      { e.source      = std::string{v->as_string()}; }
                if (const auto* v = item.find("target"))      { e.target      = std::string{v->as_string()}; }
                if (const auto* v = item.find("bidi"))        { e.bidi        = v->as_bool(false); }
                if (const auto* v = item.find("asr_replace")) { e.asr_replace = v->as_bool(false); }
                if (const auto* v = item.find("enabled"))     { e.enabled     = v->as_bool(true); }
            } else {
                migrated_legacy = true;
                std::string term;
                std::string ja;
                std::string ru;
                if (const auto* v = item.find("term"))    { term      = std::string{v->as_string()}; }
                if (const auto* v = item.find("ja"))      { ja        = std::string{v->as_string()}; }
                if (const auto* v = item.find("ru"))      { ru        = std::string{v->as_string()}; }
                if (const auto* v = item.find("enabled")) { e.enabled = v->as_bool(true); }

                if (term == ja && !ja.empty() && !ru.empty() && ja != ru) {
                    // Legacy JA->RU slang such as お砂糖 -> ВРЧ-пара must stay one-way JA->RU.
                    e.src_lang = "ja";
                    e.dst_lang = "ru";
                    e.source   = std::move(ja);
                    e.target   = std::move(ru);
                    e.bidi     = false;
                } else if (!ru.empty() && !ja.empty()) {
                    e.src_lang = "ru";
                    e.dst_lang = "ja";
                    e.source   = std::move(ru);
                    if (ja == "雰囲気 / チル") {
                        e.target = "雰囲気";
                        e.bidi   = false;
                    } else {
                        e.target = std::move(ja);
                        e.bidi   = (e.source != e.target);
                    }
                } else {
                    e.source = !term.empty() ? term : (!ru.empty() ? ru : ja);
                    e.target = !ja.empty() ? ja : (!ru.empty() ? ru : term);
                    e.bidi   = false;
                }
            }
            if (!e.source.empty() && !e.target.empty()) {
                loaded_entries.push_back(std::move(e));
            }
        }
    }

    if (migrated_legacy) {
        const bool has_vrchat_fix = std::any_of(loaded_entries.begin(), loaded_entries.end(), [](const GlossaryEntry& e) {
            return e.asr_replace && text::iequals_ascii(e.target, "VRChat");
        });
        if (!has_vrchat_fix) {
            loaded_entries.insert(loaded_entries.begin(), default_vrchat_asr_rule());
        }
    }

    if (const auto* blk = j->find("blocked_hallucinations"); blk != nullptr && blk->is_array()) {
        loaded_blocks.clear();
        for (const auto& item : *blk->as_array()) {
            if (item.is_string() && !item.as_string().empty()) {
                loaded_blocks.emplace_back(item.as_string());
            }
        }
    }

    {
        const std::lock_guard lk{mu_};
        if (j->find("entries") != nullptr) { entries = std::move(loaded_entries); }
        if (j->find("blocked_hallucinations") != nullptr) { blocked_hallucinations = std::move(loaded_blocks); }
    }
    return true;
}

bool Glossary::save(std::string_view path) const
{
    const std::filesystem::path p{text::widen(path)};
    if (p.has_parent_path()) { (void)paths::ensure_dir(text::narrow(p.parent_path().wstring())); }

    std::vector<GlossaryEntry> entries_copy;
    std::vector<std::string>   blocks_copy;
    {
        const std::lock_guard lk{mu_};
        entries_copy = entries;
        blocks_copy  = blocked_hallucinations;
    }

    Json root = Json::object();
    Json arr  = Json::array();
    for (const auto& e : entries_copy) {
        Json item = Json::object();
        item.set("src_lang", e.src_lang);
        item.set("dst_lang", e.dst_lang);
        item.set("source", e.source);
        item.set("target", e.target);
        item.set("bidi", e.bidi);
        item.set("asr_replace", e.asr_replace);
        item.set("enabled", e.enabled);
        arr.push(std::move(item));
    }
    root.set("entries", std::move(arr));

    Json blk = Json::array();
    for (const auto& s : blocks_copy) { blk.push(s); }
    root.set("blocked_hallucinations", std::move(blk));

    const std::string txt = root.dump(true);
    FILE*             f   = nullptr;
    _wfopen_s(&f, p.c_str(), L"wb");
    if (f == nullptr) { return false; }
    const std::size_t n = std::fwrite(txt.data(), 1, txt.size(), f);
    std::fclose(f);
    return n == txt.size();
}

std::string fold_utf8_case_same_len(std::string_view utf8)
{
    std::string out;
    out.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size();) {
        const auto b0 = static_cast<unsigned char>(utf8[i]);
        if (b0 < 0x80u) {
            const char c = (b0 >= 'A' && b0 <= 'Z') ? static_cast<char>(b0 - 'A' + 'a') : static_cast<char>(b0);
            out.push_back(c);
            ++i;
        } else if (i + 1 < utf8.size() && (b0 == 0xd0u || b0 == 0xd1u)) {
            const auto b1 = static_cast<unsigned char>(utf8[i + 1]);
            if (b0 == 0xd0u && b1 == 0x81u) { // Ё -> е
                out.push_back(static_cast<char>(0xd0u));
                out.push_back(static_cast<char>(0xb5u));
            } else if (b0 == 0xd1u && b1 == 0x91u) { // ё -> е
                out.push_back(static_cast<char>(0xd0u));
                out.push_back(static_cast<char>(0xb5u));
            } else if (b0 == 0xd0u && b1 >= 0x90u && b1 <= 0x9fu) { // А..П -> а..п
                out.push_back(static_cast<char>(0xd0u));
                out.push_back(static_cast<char>(b1 + 0x20u));
            } else if (b0 == 0xd0u && b1 >= 0xa0u && b1 <= 0xafu) { // Р..Я -> р..я
                out.push_back(static_cast<char>(0xd1u));
                out.push_back(static_cast<char>(b1 - 0x20u));
            } else {
                out.push_back(static_cast<char>(b0));
                out.push_back(static_cast<char>(b1));
            }
            i += 2;
        } else {
            const std::size_t len = utf8_cp_len(utf8, i);
            out.append(utf8.substr(i, len));
            i += len;
        }
    }
    return out;
}

namespace {

bool is_cjk_or_kana_cp(char32_t cp) noexcept
{
    return (cp >= 0x3000u && cp <= 0x30FFu) || // CJK symbols/punct + Hiragana + Katakana
           (cp >= 0x3400u && cp <= 0x9FFFu) || // CJK Unified Ideographs + Ext A
           (cp >= 0xF900u && cp <= 0xFAFFu) || // CJK Compatibility Ideographs
           (cp >= 0xFF01u && cp <= 0xFF9Fu);   // Fullwidth punct + Halfwidth Katakana
}

char32_t decode_cp_at(std::string_view s, std::size_t pos, std::size_t& out_len) noexcept
{
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80u) {
        out_len = 1;
        return b0;
    }
    if ((b0 & 0xe0u) == 0xc0u && pos + 1 < s.size()) {
        out_len = 2;
        return (static_cast<char32_t>(b0 & 0x1fu) << 6) |
               static_cast<char32_t>(static_cast<unsigned char>(s[pos + 1]) & 0x3fu);
    }
    if ((b0 & 0xf0u) == 0xe0u && pos + 2 < s.size()) {
        out_len = 3;
        return (static_cast<char32_t>(b0 & 0x0fu) << 12) |
               (static_cast<char32_t>(static_cast<unsigned char>(s[pos + 1]) & 0x3fu) << 6) |
               static_cast<char32_t>(static_cast<unsigned char>(s[pos + 2]) & 0x3fu);
    }
    if ((b0 & 0xf8u) == 0xf0u && pos + 3 < s.size()) {
        out_len = 4;
        return (static_cast<char32_t>(b0 & 0x07u) << 18) |
               (static_cast<char32_t>(static_cast<unsigned char>(s[pos + 1]) & 0x3fu) << 12) |
               (static_cast<char32_t>(static_cast<unsigned char>(s[pos + 2]) & 0x3fu) << 6) |
               static_cast<char32_t>(static_cast<unsigned char>(s[pos + 3]) & 0x3fu);
    }
    out_len = 1;
    return b0;
}

// Removes stray intra-word ASCII spaces emitted by SenseVoice/CTC decoders between CJK/Kana characters
// (e.g. "お 客 さ んとも 調整" -> "お客さんとも調整") while keeping spaces adjacent to Latin/ASCII words.
std::string collapse_cjk_stray_spaces(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    bool prev_cjk = false;
    for (std::size_t i = 0; i < s.size();) {
        if (s[i] == ' ') {
            std::size_t j = i;
            while (j < s.size() && s[j] == ' ') { ++j; }
            if (prev_cjk && j < s.size()) {
                std::size_t nlen = 0;
                const char32_t ncp = decode_cp_at(s, j, nlen);
                if (is_cjk_or_kana_cp(ncp)) {
                    i = j;
                    continue;
                }
            }
            out.push_back(' ');
            prev_cjk = false;
            i        = j;
            continue;
        }
        std::size_t len = 0;
        const char32_t cp = decode_cp_at(s, i, len);
        out.append(s.substr(i, len));
        prev_cjk = is_cjk_or_kana_cp(cp);
        i += len;
    }
    return out;
}

} // namespace

std::string normalize_asr_text(std::string_view text,
                               std::string_view src_lang,
                               const Glossary&  glossary)
{
    if (text.empty()) { return {}; }

    std::string cleaned_input;
    if (src_lang == "ja" || src_lang == "zh" || src_lang == "zh-tw") {
        cleaned_input = collapse_cjk_stray_spaces(text);
        text          = cleaned_input;
    }

    struct AliasRule {
        std::string      folded_alias;
        std::string_view target;
        bool             cyrillic_stem{};
    };

    std::vector<AliasRule>        rules;
    std::vector<std::string_view> parts;
    for (const auto& e : glossary.entries) {
        if (!e.enabled || !e.asr_replace || e.source.empty() || e.target.empty()) { continue; }
        if (!e.src_lang.empty() && !src_lang.empty() && e.src_lang != src_lang) { continue; }
        split_aliases(e.source, parts);
        const std::string_view tgt = text::trim(e.target);
        if (tgt.empty()) { continue; }
        for (const auto alias : parts) {
            std::string f = fold_utf8_case_same_len(alias);
            if (!f.empty()) {
                const bool stem = is_cyrillic_stem(f);
                rules.push_back({std::move(f), tgt, stem});
            }
        }
    }

    if (rules.empty()) { return std::string{text}; }

    std::stable_sort(rules.begin(), rules.end(), [](const AliasRule& a, const AliasRule& b) {
        return a.folded_alias.size() > b.folded_alias.size();
    });

    const std::string folded = fold_utf8_case_same_len(text);
    std::string       out;
    out.reserve(text.size());

    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t      matched_end = 0;
        std::string_view replacement;

        for (const auto& r : rules) {
            const std::size_t alen = r.folded_alias.size();
            if (pos + alen > folded.size()) { continue; }
            if (folded.compare(pos, alen, r.folded_alias) != 0) { continue; }

            if (is_word_at(r.folded_alias, 0) && is_word_before(folded, pos)) { continue; }

            const std::size_t end_pos = pos + alen;
            if (!is_word_at(folded, end_pos)) {
                matched_end = end_pos;
                replacement = r.target;
                break;
            }
            if (r.cyrillic_stem) {
                const std::size_t ext = match_russian_noun_ending(folded, end_pos);
                if (ext > 0) {
                    matched_end = end_pos + ext;
                    replacement = r.target;
                    break;
                }
            }
        }

        if (matched_end > pos) {
            out.append(replacement);
            pos = matched_end;
        } else {
            const std::size_t len = utf8_cp_len(text, pos);
            out.append(text.substr(pos, len));
            pos += len;
        }
    }
    return out;
}

} // namespace vrctt::core
