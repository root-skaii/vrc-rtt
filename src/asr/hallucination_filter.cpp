#include "asr/hallucination_filter.hpp"

#include "core/glossary.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace vrctt::asr {

namespace {

std::string normalize_spaces_and_trim(std::string_view in)
{
    const std::string valid_utf8 = core::text::sanitize_utf8(in);
    std::string       out;
    out.reserve(valid_utf8.size());
    bool prev_space = true;
    for (unsigned char c : valid_utf8) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        } else {
            out.push_back(static_cast<char>(c));
            prev_space = false;
        }
    }
    while (!out.empty() && out.back() == ' ') { out.pop_back(); }
    return out;
}

std::size_t utf8_cp_len(unsigned char b0) noexcept
{
    if ((b0 & 0x80u) == 0) { return 1; }
    if ((b0 & 0xe0u) == 0xc0u) { return 2; }
    if ((b0 & 0xf0u) == 0xe0u) { return 3; }
    if ((b0 & 0xf8u) == 0xf0u) { return 4; }
    return 1;
}

bool is_loop_delimiter(std::string_view cp) noexcept
{
    return cp == " " || cp == "," || cp == "-" || cp == "." || cp == "_" || cp == "/" ||
           cp == "|" || cp == "、" || cp == "。" || cp == "・" || cp == "…" ||
           cp == "〜" || cp == "~" || cp == "　";
}

bool is_trim_punct(std::string_view cp) noexcept
{
    return is_loop_delimiter(cp) || cp == "!" || cp == "?" || cp == "！" || cp == "？" ||
           cp == "(" || cp == ")" || cp == "[" || cp == "]" || cp == "「" || cp == "」" ||
           cp == "'" || cp == "\"";
}

bool contains_case_insensitive(std::string_view haystack, std::string_view needle)
{
    if (needle.empty() || haystack.size() < needle.size()) { return false; }
    if (haystack.find(needle) != std::string_view::npos) { return true; }
    const std::string h = core::fold_utf8_case_same_len(haystack);
    const std::string n = core::fold_utf8_case_same_len(needle);
    return h.find(n) != std::string::npos;
}

bool is_punctuation_or_bracket_only(std::string_view s)
{
    if (s.empty()) { return true; }
    // Common Whisper non-speech tags like "[Music]", "(applause)", "*sigh*", "...", "。"
    if ((s.front() == '[' && s.back() == ']') || (s.front() == '(' && s.back() == ')') ||
        (s.front() == '*' && s.back() == '*')) {
        return true;
    }
    bool has_word_char = false;
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t      len  = utf8_cp_len(static_cast<unsigned char>(s[i]));
        const std::size_t      end  = std::min(s.size(), i + len);
        const std::string_view cp   = s.substr(i, end - i);
        if (cp.size() == 1) {
            if (std::isalnum(static_cast<unsigned char>(cp[0]))) {
                has_word_char = true;
                break;
            }
        } else if (!is_trim_punct(cp)) {
            has_word_char = true;
            break;
        }
        i = end;
    }
    return !has_word_char;
}

bool is_isolated_noise_or_laugh(std::string_view s)
{
    std::string folded = core::fold_utf8_case_same_len(s);
    std::string core_tok;
    core_tok.reserve(folded.size());
    for (std::size_t i = 0; i < folded.size();) {
        const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(folded[i]));
        const std::size_t      end = std::min(folded.size(), i + len);
        const std::string_view cp  = std::string_view{folded}.substr(i, end - i);
        if (!is_trim_punct(cp)) { core_tok.append(cp); }
        i = end;
    }
    if (core_tok.empty()) { return true; }

    static constexpr std::array<std::string_view, 48> k_noises = {
        "笑",     "w",      "ww",     "www",    "ｗｗ",   "ｗｗｗ",
        "あ",     "ああ",   "あああ", "あっ",   "あー",
        "ん",     "んん",   "んんん", "んっ",   "んー",
        "え",     "ええ",   "おお",   "うー",
        "ふっ",   "ふっふ", "ふふ",   "ふふふ", "はは",   "ははは",
        "ha",     "haha",   "hahaha", "he",     "hehe",   "hehehe", "hoho",
        "hm",     "hmm",    "hmmm",   "hmmmm",  "mm",     "mmm",    "mmmm",   "mmmmm",  "mmhmm",
        "uh",     "uhh",    "um",     "umm",    "ah",     "ahh",
    };
    static constexpr std::array<std::string_view, 22> k_zh_noises = {
        "呃",   "嗯",   "啊",   "哦",   "哎",   "咳",   "哼",   "唉",
        "呀",   "嘛",   "唔",   "啧",   "嘶",   "嘘",
        "嘿",   "嘿嘿", "呵呵", "哈",   "哈哈", "哈哈哈", "呜",  "呜呜",
    };
    static constexpr std::array<std::string_view, 16> k_ru_noises = {
        "а", "э", "ээ", "хм", "хмм", "мм", "ммм", "эээ",
        "ха", "хаха", "хахаха", "аха", "ахах", "ахаха", "хехе", "ааа",
    };
    return std::find(k_noises.begin(), k_noises.end(), core_tok) != k_noises.end() ||
           std::find(k_zh_noises.begin(), k_zh_noises.end(), core_tok) != k_zh_noises.end() ||
           std::find(k_ru_noises.begin(), k_ru_noises.end(), core_tok) != k_ru_noises.end() ||
           core_tok == "аа";
}

// Rejects VAD-clipped single-character non-standalone fragments (e.g. "す。", "で。", "う。", "С", "Т")
// that cause translators to hallucinate entire sentences, while preserving genuine single-char words
// like Chinese "好"/"对"/"不" and Russian "Я".
bool is_clipped_single_char_fragment(std::string_view s)
{
    const std::string folded = core::fold_utf8_case_same_len(s);
    std::string       core_tok;
    core_tok.reserve(folded.size());
    std::size_t cp_count = 0;
    for (std::size_t i = 0; i < folded.size();) {
        const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(folded[i]));
        const std::size_t      end = std::min(folded.size(), i + len);
        const std::string_view cp  = std::string_view{folded}.substr(i, end - i);
        if (!is_trim_punct(cp)) {
            core_tok.append(cp);
            ++cp_count;
            if (cp_count > 1) { return false; }
        }
        i = end;
    }
    if (cp_count != 1) { return false; }

    // Decode the single UTF-8 codepoint
    const auto b0 = static_cast<unsigned char>(core_tok[0]);
    char32_t   cp = 0;
    if (b0 < 0x80u) {
        cp = b0;
    } else if ((b0 & 0xe0u) == 0xc0u && core_tok.size() == 2) {
        cp = (static_cast<char32_t>(b0 & 0x1fu) << 6) |
             static_cast<char32_t>(static_cast<unsigned char>(core_tok[1]) & 0x3fu);
    } else if ((b0 & 0xf0u) == 0xe0u && core_tok.size() == 3) {
        cp = (static_cast<char32_t>(b0 & 0x0fu) << 12) |
             (static_cast<char32_t>(static_cast<unsigned char>(core_tok[1]) & 0x3fu) << 6) |
             static_cast<char32_t>(static_cast<unsigned char>(core_tok[2]) & 0x3fu);
    }

    // Single Hiragana or Katakana (e.g. "す", "で", "う", "て", "に", "の", "っ") are almost never complete sentences.
    if ((cp >= 0x3041u && cp <= 0x309Fu) || (cp >= 0x30A1u && cp <= 0x30FFu)) {
        return true;
    }

    // Single Cyrillic consonant (e.g. "с", "т", "к", "п", "в", "н", "м", "р") is a clipped syllable; keep "я".
    static constexpr std::array<std::string_view, 24> k_cyr_cons = {
        "б", "в", "г", "д", "ж", "з", "й", "к", "л", "м", "н", "п",
        "р", "с", "т", "ф", "х", "ц", "ч", "ш", "щ", "ъ", "ы", "ь",
    };
    if (std::find(k_cyr_cons.begin(), k_cyr_cons.end(), core_tok) != k_cyr_cons.end()) {
        return true;
    }

    // Single ASCII consonant (e.g. "s", "t", "c", "k") is a clipped burst/breath.
    if (cp >= 'a' && cp <= 'z' && cp != 'a' && cp != 'i' && cp != 'o' && cp != 'u') {
        return true;
    }
    return false;
}

bool is_sentence_terminator(std::string_view cp) noexcept
{
    return cp == "." || cp == "!" || cp == "?" || cp == "。" || cp == "！" || cp == "？";
}

bool is_common_short_word(std::string_view core_tok) noexcept
{
    static constexpr std::array<std::string_view, 43> k_common = {
        // Russian
        "да", "не", "ну", "во", "ок", "но", "ой", "эй", "ау", "ты", "мы", "вы", "он",
        // English
        "ok", "no", "hi", "yo", "ya", "oh", "ow",
        // Japanese
        "はい", "うん", "いい", "いや", "そう", "えっ", "おい", "まあ",
        // Chinese
        "对", "是", "好", "行", "不", "拜拜", "你好", "早安", "晚安", "好的", "谢谢", "没事", "可以",
        // Korean
        "네", "응",
    };
    return std::find(k_common.begin(), k_common.end(), core_tok) != k_common.end() ||
           core_tok == "예" || core_tok == "뭐" || core_tok == "왜";
}

// Common spoken words humans naturally repeat 4-5x for agreement/emphasis (e.g. "да-да-да-да-да",
// "нет нет нет нет", "yes yes yes yes", "对对对对"). Intentionally excludes frequent Whisper
// silence-hallucination syllables like "うん" or single-letter fillers.
bool is_repeatable_human_word(std::string_view core_tok) noexcept
{
    static constexpr std::array<std::string_view, 42> k_words = {
        // Russian
        "да", "нет", "ок", "ну", "стой", "жди", "ладно", "пока", "алло",
        // English
        "yes", "no", "ok", "wait", "stop", "yeah", "yep", "nope", "hey",
        // Japanese
        "はい", "そう", "いい", "いや", "待って", "やばい", "すごい",
        // Chinese
        "对", "是", "好", "行", "不", "等等", "好的", "对的", "是的", "拜拜", "你好",
        // Korean
        "네", "응", "예", "아니", "잠깐", "맞아",
    };
    return std::find(k_words.begin(), k_words.end(), core_tok) != k_words.end();
}

// Collapses Whisper's short-utterance 2x/3x double-decode echoes (e.g. "Ну да. Ну да." -> "Ну да.",
// "Привет! Привет!" -> "Привет!", "好厉害！好厉害！" -> "好厉害！",
// "Что-то ноль это такое Что-то ноль это такое" -> "Что-то ноль это такое") while leaving
// intentional short double-words ("да, да", "wait wait", "ладно ладно") and 4+x hallucination loops intact.
void collapse_utterance_echoes(std::string& text)
{
    // Pass 1: Collapse consecutive 2x or 3x identical sentences separated by sentence punctuation (. ! ? 。 ！ ？).
    struct Sentence {
        std::size_t start{0};
        std::size_t end{0};
        std::string key;
        std::size_t key_chars{0};
        bool        has_term{false};
    };

    std::vector<Sentence> sents;
    std::size_t           seg_start = 0;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(text[i]));
        const std::size_t      end = std::min(text.size(), i + len);
        const std::string_view cp  = std::string_view{text}.substr(i, end - i);
        if (is_sentence_terminator(cp)) {
            std::size_t term_end = end;
            while (term_end < text.size()) {
                const std::size_t      nlen = utf8_cp_len(static_cast<unsigned char>(text[term_end]));
                const std::size_t      nend = std::min(text.size(), term_end + nlen);
                const std::string_view ncp  = std::string_view{text}.substr(term_end, nend - term_end);
                if (!is_sentence_terminator(ncp)) { break; }
                term_end = nend;
            }
            sents.push_back({seg_start, term_end, {}, 0, true});
            seg_start = term_end;
            while (seg_start < text.size() && text[seg_start] == ' ') { ++seg_start; }
            i = seg_start;
            continue;
        }
        i = end;
    }
    if (seg_start < text.size()) {
        sents.push_back({seg_start, text.size(), {}, 0, false});
    }

    if (sents.size() >= 2) {
        for (auto& s : sents) {
            const std::string folded = core::fold_utf8_case_same_len(std::string_view{text}.substr(s.start, s.end - s.start));
            for (std::size_t i = 0; i < folded.size();) {
                const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(folded[i]));
                const std::size_t      end = std::min(folded.size(), i + len);
                const std::string_view cp  = std::string_view{folded}.substr(i, end - i);
                if (!is_trim_punct(cp)) {
                    s.key.append(cp);
                    ++s.key_chars;
                }
                i = end;
            }
        }

        std::string rebuilt;
        bool        changed = false;
        for (std::size_t idx = 0; idx < sents.size();) {
            std::size_t run_end = idx + 1;
            if (sents[idx].key_chars >= 2 && sents[idx].has_term) {
                while (run_end < sents.size() && sents[run_end].key == sents[idx].key) {
                    ++run_end;
                }
            }
            const std::size_t run_len = run_end - idx;
            if (run_len == 2 || run_len == 3) {
                if (!rebuilt.empty() && rebuilt.back() != ' ') { rebuilt.push_back(' '); }
                rebuilt.append(std::string_view{text}.substr(sents[idx].start, sents[idx].end - sents[idx].start));
                changed = true;
                idx     = run_end;
            } else {
                for (std::size_t k = idx; k < run_end; ++k) {
                    if (!rebuilt.empty() && rebuilt.back() != ' ') { rebuilt.push_back(' '); }
                    rebuilt.append(std::string_view{text}.substr(sents[k].start, sents[k].end - sents[k].start));
                }
                idx = run_end;
            }
        }
        if (changed) {
            text = normalize_spaces_and_trim(rebuilt);
            return;
        }
    }

    // Pass 2: Collapse unpunctuated 2x/3x whole-utterance Whisper echoes separated by whitespace
    // (e.g. "Что-то ноль это такое Что-то ноль это такое" or "надопры надопры").
    struct CpSpan {
        std::string_view cp;
        std::size_t      byte_start;
        std::size_t      byte_end;
    };
    const std::string   folded = core::fold_utf8_case_same_len(text);
    std::vector<CpSpan> seq;
    seq.reserve(text.size());
    for (std::size_t i = 0; i < folded.size();) {
        const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(folded[i]));
        const std::size_t      end = std::min(folded.size(), i + len);
        const std::string_view cp  = std::string_view{folded}.substr(i, end - i);
        if (!is_trim_punct(cp)) {
            seq.push_back({cp, i, end});
        }
        i = end;
    }

    const std::size_t total = seq.size();
    for (std::size_t reps : {std::size_t{2}, std::size_t{3}}) {
        if (total < reps * 6 || (total % reps) != 0) { continue; }
        const std::size_t unit = total / reps;

        bool all_match = true;
        for (std::size_t r = 1; r < reps && all_match; ++r) {
            for (std::size_t k = 0; k < unit; ++k) {
                if (seq[k].cp != seq[r * unit + k].cp) {
                    all_match = false;
                    break;
                }
            }
        }
        if (!all_match) { continue; }

        // If `first_chunk` is itself a repeat (e.g. `A A` inside `A A A A`), the whole utterance is
        // actually a 4+x Whisper loop - leave it for `handle_repetition_loops` rather than collapsing.
        bool sub_periodic = false;
        for (std::size_t sub_reps = 2; sub_reps <= unit && !sub_periodic; ++sub_reps) {
            if ((unit % sub_reps) != 0) { continue; }
            const std::size_t sub_u = unit / sub_reps;
            bool sub_ok = true;
            for (std::size_t sr = 1; sr < sub_reps && sub_ok; ++sr) {
                for (std::size_t k = 0; k < sub_u; ++k) {
                    if (seq[k].cp != seq[sr * sub_u + k].cp) {
                        sub_ok = false;
                        break;
                    }
                }
            }
            if (sub_ok) { sub_periodic = true; }
        }
        if (sub_periodic) { continue; }

        // Require whitespace boundary between repetitions (and no comma/hyphen intentional phrasing like "ну да, ну да").
        bool clean_space_boundaries = true;
        for (std::size_t r = 0; r + 1 < reps; ++r) {
            const std::size_t gap_start = seq[(r + 1) * unit - 1].byte_end;
            const std::size_t gap_end   = seq[(r + 1) * unit].byte_start;
            const std::string_view gap  = std::string_view{text}.substr(gap_start, gap_end - gap_start);
            if (gap.find(' ') == std::string_view::npos || gap.find(',') != std::string_view::npos) {
                clean_space_boundaries = false;
                break;
            }
        }
        if (!clean_space_boundaries) { continue; }

        // Require either a multi-word clause (>= 6 content chars) or a single long word (>= 7 content chars).
        const std::string_view first_chunk = std::string_view{text}.substr(0, seq[unit - 1].byte_end);
        const bool             multi_word  = (first_chunk.find(' ') != std::string_view::npos);
        if ((multi_word && unit >= 6) || unit >= 7) {
            text = normalize_spaces_and_trim(first_chunk);
            return;
        }
    }
}

// Strips trailing runaway Whisper repetition tails when meaningful speech precedes them,
// or returns false if the utterance is dominated by a single/multi-character hallucination loop.
bool handle_repetition_loops(std::string& text, float avg_no_speech_prob, float avg_logprob)
{
    struct CpRef {
        std::string_view cp;
        std::size_t      byte_start;
    };

    const std::string  folded = core::fold_utf8_case_same_len(text);
    std::vector<CpRef> seq;
    seq.reserve(text.size());

    for (std::size_t i = 0; i < folded.size();) {
        const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(folded[i]));
        const std::size_t      end = std::min(folded.size(), i + len);
        const std::string_view cp  = std::string_view{folded}.substr(i, end - i);
        if (!is_loop_delimiter(cp)) {
            seq.push_back({cp, i});
        }
        i = end;
    }

    const std::size_t total = seq.size();
    if (total < 4) { return true; }

    for (std::size_t i = 0; i < total; ++i) {
        const std::size_t max_u = std::min<std::size_t>(12, (total - i) / 2);
        for (std::size_t u = 1; u <= max_u; ++u) {
            std::size_t rep = 1;
            while (i + (rep + 1) * u <= total) {
                bool match = true;
                for (std::size_t k = 0; k < u; ++k) {
                    if (seq[i + k].cp != seq[i + rep * u + k].cp) {
                        match = false;
                        break;
                    }
                }
                if (!match) { break; }
                ++rep;
            }

            bool is_loop = false;
            if (u == 1) {
                is_loop = (rep >= 6) || (rep >= 4 && rep * 5 >= total * 4);
            } else if (u <= 3) {
                is_loop = (rep >= 5) || (rep >= 4 && (rep * u * 4) >= total * 3);
            } else {
                is_loop = (rep >= 4);
            }
            if (!is_loop) { continue; }

            // Human stuttering inside a real sentence (e.g. "wait wait wait wait, hold on!",
            // "нет нет нет нет, не иди туда!", "Сум, да-да-да-да-да"), OR standalone repeated human affirmations
            // (e.g. "да-да-да-да-да", "да да да да", "对对对对") when ASR confidence is solid:
            // collapse the repetition to 2 repeats instead of dropping the whole message.
            // Pure standalone Whisper hallucination loops remain rejected.
            const std::size_t run_chars      = rep * u;
            const std::size_t non_loop_chars = (total > run_chars) ? (total - run_chars) : 0;

            bool allow_collapse = (u >= 2 && rep <= 6 && non_loop_chars >= 2);
            if (!allow_collapse && non_loop_chars == 0 && rep <= 5 &&
                avg_no_speech_prob <= 0.45f && avg_logprob >= -0.85f) {
                std::string unit_str;
                for (std::size_t k = 0; k < u; ++k) { unit_str.append(seq[i + k].cp); }
                if (is_repeatable_human_word(unit_str)) {
                    allow_collapse = true;
                }
            }

            if (allow_collapse) {
                const std::size_t keep_end_idx  = i + 2 * u;
                const std::size_t run_end_idx   = i + run_chars;
                const std::size_t cut_from_byte = seq[keep_end_idx].byte_start;
                std::size_t       cut_to_byte   = (run_end_idx < total) ? seq[run_end_idx].byte_start : text.size();
                // Preserve punctuation (e.g. comma/period) attached immediately after the repeated run.
                if (run_end_idx < total) {
                    const std::size_t last_loop_end =
                        seq[run_end_idx - 1].byte_start + seq[run_end_idx - 1].cp.size();
                    if (last_loop_end < cut_to_byte) {
                        cut_to_byte = last_loop_end;
                    }
                }
                if (cut_from_byte < cut_to_byte && cut_to_byte <= text.size()) {
                    std::string collapsed = text.substr(0, cut_from_byte);
                    while (!collapsed.empty() &&
                           (collapsed.back() == ' ' || collapsed.back() == ',' || collapsed.back() == '-')) {
                        collapsed.pop_back();
                    }
                    if (cut_to_byte < text.size()) {
                        std::string_view tail = std::string_view{text}.substr(cut_to_byte);
                        while (!tail.empty() && tail.front() == ' ') { tail.remove_prefix(1); }
                        if (!tail.empty()) {
                            const std::string_view first_cp = tail.substr(0, utf8_cp_len(static_cast<unsigned char>(tail[0])));
                            if (!collapsed.empty() && !is_trim_punct(first_cp)) {
                                collapsed.push_back(' ');
                            }
                            collapsed.append(tail);
                        }
                    }
                    text = normalize_spaces_and_trim(collapsed);
                    return !text.empty() && handle_repetition_loops(text, avg_no_speech_prob, avg_logprob);
                }
            }

            // Preserve clean leading speech when a long runaway tail (>= 6 repeats) starts after >= 12 content chars.
            std::string prefix = text.substr(0, seq[i].byte_start);
            while (!prefix.empty()) {
                bool trimmed = false;
                for (const char* d : {" ", ",", "-", ".", "、", "。", "・", "〜", "~"}) {
                    const std::string_view dv{d};
                    if (prefix.ends_with(dv)) {
                        prefix.resize(prefix.size() - dv.size());
                        trimmed = true;
                        break;
                    }
                }
                if (!trimmed) { break; }
            }

            if (rep >= 6 && i >= 12 && core::text::utf8_char_count(prefix) >= 12) {
                text = std::move(prefix);
                return handle_repetition_loops(text, avg_no_speech_prob, avg_logprob);
            }
            return false;
        }
    }
    return true;
}

} // namespace

FilterDecision filter_asr_output(std::string_view                raw_text,
                                 float                           avg_no_speech_prob,
                                 const std::vector<std::string>& blocklist,
                                 float                           avg_logprob)
{
    FilterDecision d;
    d.cleaned_text = normalize_spaces_and_trim(raw_text);

    if (d.cleaned_text.empty()) {
        d.reject_reason = "empty";
        return d;
    }
    const std::size_t n_chars = core::text::utf8_char_count(d.cleaned_text);
    if (avg_no_speech_prob > 0.72f && n_chars < 18) {
        d.reject_reason = "high no_speech_prob";
        return d;
    }
    if (avg_logprob < -0.95f && avg_no_speech_prob > 0.52f) {
        d.reject_reason = "low-confidence non-speech";
        return d;
    }
    if (avg_logprob < -1.35f && n_chars < 12) {
        d.reject_reason = "very low ASR confidence";
        return d;
    }
    if (avg_logprob < -0.70f && n_chars <= 4) {
        // Count non-punctuation content chars; reject ambiguous 1-2 char breath/noise guesses with uncertain logprob,
        // while giving common real 1-2 char conversational replies ("Да", "Ок", "Нет", "はい", "对", "拜拜", "네")
        // much more headroom so brief spoken words are not falsely dropped.
        const std::string folded = core::fold_utf8_case_same_len(d.cleaned_text);
        std::string       core_tok;
        std::size_t       content_chars = 0;
        for (std::size_t i = 0; i < folded.size();) {
            const std::size_t      len = utf8_cp_len(static_cast<unsigned char>(folded[i]));
            const std::size_t      end = std::min(folded.size(), i + len);
            const std::string_view cp  = std::string_view{folded}.substr(i, end - i);
            if (!is_trim_punct(cp)) {
                core_tok.append(cp);
                ++content_chars;
            }
            i = end;
        }
        if (content_chars <= 2) {
            const bool known_word = is_common_short_word(core_tok);
            if (!known_word || avg_logprob < -1.05f || avg_no_speech_prob > 0.65f) {
                d.reject_reason = "uncertain tiny fragment";
                return d;
            }
        }
    }
    if (is_punctuation_or_bracket_only(d.cleaned_text)) {
        d.reject_reason = "non-speech tag/punctuation";
        return d;
    }
    collapse_utterance_echoes(d.cleaned_text);
    if (!handle_repetition_loops(d.cleaned_text, avg_no_speech_prob, avg_logprob) || d.cleaned_text.empty()) {
        d.reject_reason = "repetition loop";
        return d;
    }
    if (is_isolated_noise_or_laugh(d.cleaned_text)) {
        d.reject_reason = "non-speech laugh/filler";
        return d;
    }
    if (is_clipped_single_char_fragment(d.cleaned_text)) {
        d.reject_reason = "clipped single-char fragment";
        return d;
    }
    for (const auto& phrase : blocklist) {
        if (!phrase.empty() && contains_case_insensitive(d.cleaned_text, phrase)) {
            d.reject_reason = "hallucination blocklist: " + phrase;
            return d;
        }
    }

    d.keep = true;
    return d;
}

unsigned detect_utf8_scripts(std::string_view utf8) noexcept
{
    struct ScriptRange {
        char32_t lo;
        char32_t hi;
        unsigned bit;
    };
    static constexpr ScriptRange k_ranges[] = {
        {0x0041u, 0x005Au, script_latin},
        {0x0061u, 0x007Au, script_latin},
        {0x00C0u, 0x00D6u, script_latin},
        {0x00D8u, 0x00F6u, script_latin},
        {0x00F8u, 0x024Fu, script_latin},
        {0x0370u, 0x03FFu, script_greek},
        {0x0400u, 0x04FFu, script_cyrillic},
        {0x0590u, 0x05FFu, script_hebrew},
        {0x0600u, 0x06FFu, script_arabic},
        {0x0900u, 0x097Fu, script_devanagari},
        {0x0E00u, 0x0E7Fu, script_thai},
        {0x1100u, 0x11FFu, script_hangul},
        {0x1E00u, 0x1EFFu, script_latin},
        {0x1F00u, 0x1FFFu, script_greek},
        {0x3040u, 0x309Fu, script_kana},
        {0x30A0u, 0x30FFu, script_kana},
        {0x3130u, 0x318Fu, script_hangul},
        {0x3400u, 0x4DBFu, script_han},
        {0x4E00u, 0x9FFFu, script_han},
        {0xAC00u, 0xD7AFu, script_hangul},
        {0xF900u, 0xFAFFu, script_han},
        {0xFF66u, 0xFF9Fu, script_kana},
        {0x20000u, 0x2EBFFu, script_han},
    };

    auto is_cont = [&](std::size_t idx) noexcept -> bool {
        return idx < utf8.size() && (static_cast<unsigned char>(utf8[idx]) & 0xc0u) == 0x80u;
    };

    unsigned mask = script_none;
    for (std::size_t i = 0; i < utf8.size();) {
        const auto b0 = static_cast<unsigned char>(utf8[i]);
        char32_t   cp = 0;
        if (b0 < 0x80u) {
            cp = b0;
            ++i;
        } else if ((b0 & 0xe0u) == 0xc0u && is_cont(i + 1)) {
            cp = (static_cast<char32_t>(b0 & 0x1fu) << 6) |
                 static_cast<char32_t>(static_cast<unsigned char>(utf8[i + 1]) & 0x3fu);
            i += 2;
        } else if ((b0 & 0xf0u) == 0xe0u && is_cont(i + 1) && is_cont(i + 2)) {
            cp = (static_cast<char32_t>(b0 & 0x0fu) << 12) |
                 (static_cast<char32_t>(static_cast<unsigned char>(utf8[i + 1]) & 0x3fu) << 6) |
                 static_cast<char32_t>(static_cast<unsigned char>(utf8[i + 2]) & 0x3fu);
            i += 3;
        } else if ((b0 & 0xf8u) == 0xf0u && is_cont(i + 1) && is_cont(i + 2) && is_cont(i + 3)) {
            cp = (static_cast<char32_t>(b0 & 0x07u) << 18) |
                 (static_cast<char32_t>(static_cast<unsigned char>(utf8[i + 1]) & 0x3fu) << 12) |
                 (static_cast<char32_t>(static_cast<unsigned char>(utf8[i + 2]) & 0x3fu) << 6) |
                 static_cast<char32_t>(static_cast<unsigned char>(utf8[i + 3]) & 0x3fu);
            i += 4;
        } else {
            ++i;
            continue;
        }

        for (const auto& r : k_ranges) {
            if (cp >= r.lo && cp <= r.hi) {
                mask |= r.bit;
                break;
            }
        }
    }
    return mask;
}

bool matches_locked_asr_script(std::string_view text, std::string_view lang_code) noexcept
{
    if (lang_code.empty() || lang_code == "auto") { return true; }
    const unsigned mask = detect_utf8_scripts(text);
    if (mask == script_none) { return true; }

    // Allow universal cross-language VRChat/gaming loanwords even when locked to a non-Latin script (e.g. "Okay." in RU).
    if (mask == script_latin) {
        std::string tok;
        tok.reserve(text.size());
        for (unsigned char c : text) {
            if (std::isalnum(c)) { tok.push_back(static_cast<char>(std::tolower(c))); }
        }
        static constexpr std::array<std::string_view, 16> k_universal = {
            "ok", "okay", "gg", "afk", "brb", "vr", "vrc", "vrchat",
            "fps", "ping", "dm", "npc", "lol", "omg", "wow", "wtf",
        };
        if (std::find(k_universal.begin(), k_universal.end(), tok) != k_universal.end()) {
            return true;
        }
    }

    struct LangScriptRule {
        std::string_view code;
        unsigned         required_any;
        unsigned         allowed;
    };
    static constexpr LangScriptRule k_rules[] = {
        {"zh",    script_han,                  script_han | script_latin},
        {"zh-tw", script_han,                  script_han | script_latin},
        {"ja",    script_kana | script_han,    script_kana | script_han | script_latin},
        {"ko",    script_hangul,               script_hangul | script_han | script_latin},
        {"ru",    script_cyrillic,             script_cyrillic | script_latin},
        {"uk",    script_cyrillic,             script_cyrillic | script_latin},
        {"el",    script_greek,                script_greek | script_latin},
        {"ar",    script_arabic,               script_arabic | script_latin},
        {"hi",    script_devanagari,           script_devanagari | script_latin},
        {"th",    script_thai,                 script_thai | script_latin},
        {"he",    script_hebrew,               script_hebrew | script_latin},
    };

    unsigned required_any = script_latin;
    unsigned allowed      = script_latin;
    for (const auto& r : k_rules) {
        if (r.code == lang_code) {
            required_any = r.required_any;
            allowed      = r.allowed;
            break;
        }
    }
    return (mask & required_any) != 0u && (mask & ~allowed) == 0u;
}

} // namespace vrctt::asr
