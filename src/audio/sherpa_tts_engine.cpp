#include "audio/sherpa_tts_engine.hpp"

#include "asr/sherpa_c_api.h"
#include "asr/sherpa_engine.hpp"
#include "audio/tts_engine.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <utility>

namespace vrctt::audio {

namespace {

std::string find_file_matching(std::string_view dir,
                               std::string_view contains_lo,
                               std::string_view suffix_lo,
                               std::string_view prefer_substr_lo = "int8")
{
    std::error_code ec;
    const auto      root = std::filesystem::path{core::text::widen(dir)};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }

    std::string fallback;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_regular_file(ec)) { continue; }
        const std::string name = core::text::to_lower_ascii(core::text::narrow(entry.path().filename().wstring()));
        if (!contains_lo.empty() && name.find(contains_lo) == std::string::npos) { continue; }
        if (!suffix_lo.empty() && !name.ends_with(suffix_lo)) { continue; }
        // Guard against Git LFS pointer stubs (e.g. 133-byte model.int8.onnx in vits-melo-tts-zh_en.tar.bz2).
        if (suffix_lo == ".onnx") {
            const auto fsz = entry.file_size(ec);
            if (ec || fsz < 4096) { continue; }
        }
        const std::string full = core::text::narrow(entry.path().wstring());
        if (!prefer_substr_lo.empty() && name.find(prefer_substr_lo) != std::string::npos) {
            return full;
        }
        if (fallback.empty()) { fallback = full; }
    }
    return fallback;
}

std::string find_dir_named(std::string_view dir, std::string_view exact_lo)
{
    std::error_code ec;
    const auto      root = std::filesystem::path{core::text::widen(dir)};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_directory(ec)) { continue; }
        const std::string name = core::text::to_lower_ascii(core::text::narrow(entry.path().filename().wstring()));
        if (name == exact_lo) {
            return core::text::narrow(entry.path().wstring());
        }
    }
    return {};
}

std::string join_files_by_pattern(std::string_view dir, std::string_view prefix_lo, std::string_view suffix_lo)
{
    std::error_code ec;
    const auto      root = std::filesystem::path{core::text::widen(dir)};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }

    std::vector<std::string> found;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_regular_file(ec)) { continue; }
        const std::string name = core::text::to_lower_ascii(core::text::narrow(entry.path().filename().wstring()));
        if (!prefix_lo.empty() && !name.starts_with(prefix_lo)) { continue; }
        if (!suffix_lo.empty() && !name.ends_with(suffix_lo)) { continue; }
        found.push_back(core::text::narrow(entry.path().wstring()));
    }
    if (found.empty()) { return {}; }

    // Order Chinese FST normalizers consistently: phone -> date -> number -> others.
    auto rank = [](const std::string& p) -> int {
        const std::string fn = core::text::to_lower_ascii(
            core::text::narrow(std::filesystem::path{core::text::widen(p)}.filename().wstring()));
        if (fn.find("phone") != std::string::npos)  { return 0; }
        if (fn.find("date") != std::string::npos)   { return 1; }
        if (fn.find("number") != std::string::npos) { return 2; }
        return 3;
    };
    std::sort(found.begin(), found.end(), [&](const std::string& a, const std::string& b) {
        const int ra = rank(a), rb = rank(b);
        return (ra != rb) ? (ra < rb) : (a < b);
    });

    std::string out;
    for (std::size_t i = 0; i < found.size(); ++i) {
        if (i > 0) { out.push_back(','); }
        out += found[i];
    }
    return out;
}

bool load_wav_mono_float(std::string_view wav_path, std::vector<float>& samples_out, int& sr_out)
{
    samples_out.clear();
    sr_out = 0;
    if (wav_path.empty()) { return false; }

    std::ifstream ifs{std::filesystem::path{core::text::widen(wav_path)}, std::ios::binary | std::ios::ate};
    if (!ifs.is_open()) { return false; }
    const std::streamoff sz = ifs.tellg();
    if (sz <= 44 || sz > 32 * 1024 * 1024) { return false; }
    ifs.seekg(0);

    std::vector<std::uint8_t> raw(static_cast<std::size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), sz)) { return false; }

    WavPcm pcm{};
    if (!parse_wav_pcm(raw, pcm) || pcm.samples.empty() || pcm.channels == 0) { return false; }

    const std::size_t frames = pcm.samples.size() / pcm.channels;
    samples_out.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        float acc = 0.0f;
        for (std::uint16_t ch = 0; ch < pcm.channels; ++ch) {
            acc += static_cast<float>(pcm.samples[i * pcm.channels + ch]) / 32768.0f;
        }
        samples_out[i] = acc / static_cast<float>(pcm.channels);
    }
    sr_out = static_cast<int>(pcm.sample_rate);
    return !samples_out.empty();
}

std::unordered_set<std::string> load_ascii_lexicon_words(std::string_view csv_paths)
{
    std::unordered_set<std::string> words;
    if (csv_paths.empty()) { return words; }

    std::size_t pos = 0;
    while (pos < csv_paths.size()) {
        std::size_t comma = csv_paths.find(',', pos);
        if (comma == std::string_view::npos) { comma = csv_paths.size(); }
        const std::string_view path_sv = core::text::trim(csv_paths.substr(pos, comma - pos));
        pos                            = comma + 1;
        if (path_sv.empty()) { continue; }

        std::ifstream ifs{std::filesystem::path{core::text::widen(path_sv)}, std::ios::binary};
        if (!ifs.is_open()) { continue; }
        std::string line;
        while (std::getline(ifs, line)) {
            if (line.empty()) { continue; }
            std::size_t sep = 0;
            while (sep < line.size() && line[sep] != ' ' && line[sep] != '\t' && line[sep] != '\r') {
                ++sep;
            }
            if (sep == 0) { continue; }
            bool all_ascii_word = true;
            for (std::size_t i = 0; i < sep; ++i) {
                const unsigned char c = static_cast<unsigned char>(line[i]);
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\'' || c == '-')) {
                    all_ascii_word = false;
                    break;
                }
            }
            if (!all_ascii_word) { continue; }
            words.insert(core::text::to_lower_ascii(std::string_view{line.data(), sep}));
        }
    }
    return words;
}

bool is_ascii_alpha(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ascii_upper(char c) noexcept
{
    return (c >= 'A' && c <= 'Z');
}

bool is_ascii_lower(char c) noexcept
{
    return (c >= 'a' && c <= 'z');
}

std::vector<std::string> split_camel_and_acronyms(std::string_view word)
{
    std::vector<std::string> parts;
    if (word.empty()) { return parts; }
    std::size_t start = 0;
    for (std::size_t i = 1; i < word.size(); ++i) {
        const char prev = word[i - 1];
        const char cur  = word[i];
        const char next = (i + 1 < word.size()) ? word[i + 1] : '\0';
        const bool lower_to_upper = is_ascii_lower(prev) && is_ascii_upper(cur);
        const bool acronym_to_word =
            is_ascii_upper(prev) && is_ascii_upper(cur) && is_ascii_lower(next);
        if (lower_to_upper || acronym_to_word) {
            parts.emplace_back(word.substr(start, i - start));
            start = i;
        }
    }
    parts.emplace_back(word.substr(start));
    return parts;
}

std::vector<std::string> segment_word_with_lexicon(std::string_view                       lo,
                                                   const std::unordered_set<std::string>& known)
{
    const std::size_t n = lo.size();
    if (n == 0) { return {}; }

    constexpr int k_inf = 1'000'000;
    std::vector<int>         dp(n + 1, k_inf);
    std::vector<std::size_t> prev_idx(n + 1, 0);
    dp[0] = 0;

    for (std::size_t i = 0; i < n; ++i) {
        if (dp[i] >= k_inf) { continue; }
        const std::size_t max_len = std::min<std::size_t>(24, n - i);
        for (std::size_t len = 1; len <= max_len; ++len) {
            std::string sub{lo.substr(i, len)};
            if (known.find(sub) == known.end()) { continue; }
            // Strongly prefer longer real words over 2-letter fragments or single letters.
            const int cost = (len >= 4) ? 8 : (len == 3) ? 10 : (len == 2) ? 16 : 30;
            if (dp[i] + cost < dp[i + len]) {
                dp[i + len]       = dp[i] + cost;
                prev_idx[i + len] = i;
            }
        }
    }

    if (dp[n] >= k_inf) {
        // Fallback: spell out letters that exist in lexicon
        std::vector<std::string> letters;
        for (char c : lo) {
            std::string s(1, c);
            if (known.find(s) != known.end()) { letters.push_back(std::move(s)); }
        }
        return letters;
    }

    std::vector<std::string> out;
    for (std::size_t cur = n; cur > 0; cur = prev_idx[cur]) {
        const std::size_t p = prev_idx[cur];
        out.emplace_back(lo.substr(p, cur - p));
    }
    std::reverse(out.begin(), out.end());
    return out;
}

void resolve_single_english_token(std::string_view                       raw,
                                  const std::unordered_set<std::string>& known,
                                  std::vector<std::string>&              out_tokens,
                                  int                                    depth = 0)
{
    if (raw.empty() || depth > 4) { return; }
    const std::string lo = core::text::to_lower_ascii(raw);

    // 1. Exact lexicon hit — preserve original casing/pronunciation verbatim.
    if (known.find(lo) != known.end()) {
        out_tokens.emplace_back(raw);
        return;
    }

    // 2. Strip trailing possessive "'s" (e.g. "VRChat's" -> "v r chats" / "v r chat's").
    if (lo.size() > 2 && lo.ends_with("'s")) {
        const std::size_t before = out_tokens.size();
        resolve_single_english_token(raw.substr(0, raw.size() - 2), known, out_tokens, depth + 1);
        if (out_tokens.size() > before) {
            const std::string last_lo = core::text::to_lower_ascii(out_tokens.back());
            if (known.find(last_lo + "'s") != known.end()) {
                out_tokens.back() += "'s";
            } else if (known.find(last_lo + "s") != known.end()) {
                out_tokens.back() += "s";
            }
        }
        return;
    }

    // 3. Curated phonetic expansions for popular VRChat / AI / gaming / anime terms
    //    that are missing from static Kokoro lexicons.
    static constexpr std::pair<std::string_view, std::string_view> k_overrides[] = {
        {"vrchat",      "v r chat"},
        {"deepseek",    "deep seek"},
        {"openai",      "open a i"},
        {"chatgpt",     "chat g p t"},
        {"gptsovits",   "g p t so v i t s"},
        {"sovits",      "so v i t s"},
        {"voicevox",    "voice vox"},
        {"aivisspeech", "eye v i s speech"},
        {"aivis",       "eye v i s"},
        {"vtuber",      "v tuber"},
        {"vtubers",     "v tubers"},
        {"github",      "git hub"},
        {"tiktok",      "tick talk"},
        {"roblox",      "row blocks"},
        {"bilibili",    "billy billy"},
        {"qwen",        "queen"},
        {"onnx",        "on x"},
        {"gguf",        "g g u f"},
        {"vram",        "v ram"},
        {"vulkan",      "vulcan"},
        {"cuda",        "coo da"},
        {"macos",       "mac o s"},
        {"ios",         "i o s"},
        {"wifi",        "why fie"},
        {"waifu",       "wife ooh"},
        {"senpai",      "sen pie"},
        {"neko",        "neck o"},
        {"miku",        "me coo"},
        {"genshin",     "gen shin"},
        {"honkai",      "honk eye"},
        {"valorant",    "valor ant"},
        {"fullbody",    "full body"},
        {"headpat",     "head pat"},
        {"headpats",    "head pats"},
        {"catgirl",     "cat girl"},
        {"catgirls",    "cat girls"},
        {"foxgirl",     "fox girl"},
        {"foxgirls",    "fox girls"},
        {"vrc",         "v r c"},
        {"fbt",         "f b t"},
        {"osc",         "o s c"},
        {"tts",         "t t s"},
        {"asr",         "a s r"},
        {"vad",         "v a d"},
        {"llm",         "l l m"},
        {"rtt",         "r t t"},
        {"gpt",         "g p t"},
        {"gpu",         "g p u"},
        {"cpu",         "c p u"},
        {"rtx",         "r t x"},
        {"gtx",         "g t x"},
        {"amd",         "a m d"},
        {"fps",         "f p s"},
        {"afk",         "a f k"},
        {"brb",         "b r b"},
        {"npc",         "n p c"},
        {"rpg",         "r p g"},
        {"pvp",         "p v p"},
        {"pve",         "p v e"},
        {"dlc",         "d l c"},
        {"api",         "a p i"},
        {"sdk",         "s d k"},
        {"usb",         "u s b"},
        {"url",         "u r l"},
        {"bgm",         "b g m"},
        {"sfx",         "s f x"},
        {"dm",          "d m"},
        {"pm",          "p m"},
        {"pc",          "p c"},
        {"vr",          "v r"},
        {"ar",          "a r"},
        {"ui",          "u i"},
        {"ux",          "u x"},
        {"lol",         "l o l"},
        {"obs",         "o b s"},
        {"dlss",        "d l s s"},
        {"hdmi",        "h d m i"},
        {"asmr",        "a s m r"},
    };
    for (const auto& [k, repl] : k_overrides) {
        if (lo == k) {
            std::size_t p = 0;
            while (p < repl.size()) {
                std::size_t sp = repl.find(' ', p);
                if (sp == std::string_view::npos) { sp = repl.size(); }
                const std::string_view piece = repl.substr(p, sp - p);
                p                            = sp + 1;
                if (!piece.empty()) {
                    resolve_single_english_token(piece, known, out_tokens, depth + 1);
                }
            }
            return;
        }
    }

    // 4. All-caps short acronyms not in lexicon (e.g. "VRC", "NVME", "VRAM") -> spell out letter-by-letter.
    bool all_upper = true;
    for (char c : raw) {
        if (!is_ascii_upper(c)) {
            all_upper = false;
            break;
        }
    }
    if (all_upper && raw.size() >= 2 && raw.size() <= 5) {
        for (char c : lo) {
            std::string s(1, c);
            if (known.find(s) != known.end()) { out_tokens.push_back(std::move(s)); }
        }
        return;
    }

    // 5. Split CamelCase / Acronym boundaries (e.g. "VoiceChat" -> "Voice" + "Chat", "SteamVR" -> "Steam" + "VR").
    const auto camel = split_camel_and_acronyms(raw);
    if (camel.size() > 1) {
        for (const auto& part : camel) {
            resolve_single_english_token(part, known, out_tokens, depth + 1);
        }
        return;
    }

    // 6. Dynamic-programming decomposition into valid lexicon words (handles lowercase compounds
    //    like "voicechat", "livestream", "speedrun", "animegirl" and falls back cleanly to letters).
    std::string alpha_only;
    alpha_only.reserve(lo.size());
    for (char c : lo) {
        if (is_ascii_lower(c)) { alpha_only.push_back(c); }
    }
    const auto segs = segment_word_with_lexicon(alpha_only, known);
    if (!segs.empty()) {
        for (const auto& s : segs) { out_tokens.push_back(s); }
    } else {
        out_tokens.emplace_back(raw);
    }
}

} // namespace

std::string resolve_lexicon_oov_text(std::string_view                       text,
                                     const std::unordered_set<std::string>& known_en_words)
{
    // Only run when the model has an English lexicon containing at least basic single letters.
    if (text.empty() || known_en_words.empty() ||
        known_en_words.find("a") == known_en_words.end() ||
        known_en_words.find("z") == known_en_words.end()) {
        return std::string{text};
    }

    std::string out;
    out.reserve(text.size() + 32);

    std::size_t i = 0;
    while (i < text.size()) {
        if (!is_ascii_alpha(text[i])) {
            // Separate trailing letter-adjacent digits cleanly (e.g. "RTX4090" -> "r t x 4090")
            out.push_back(text[i]);
            ++i;
            continue;
        }

        // Collect contiguous ASCII letter token (including interior apostrophe like "don't" / "VRChat's").
        const std::size_t start = i;
        while (i < text.size()) {
            if (is_ascii_alpha(text[i])) {
                ++i;
            } else if (text[i] == '\'' && i > start && (i + 1) < text.size() && is_ascii_alpha(text[i + 1])) {
                ++i;
            } else {
                break;
            }
        }

        const std::string_view tok = text.substr(start, i - start);
        const std::string      lo  = core::text::to_lower_ascii(tok);
        const bool             hit = (known_en_words.find(lo) != known_en_words.end());
        const bool             next_is_digit = (i < text.size() && text[i] >= '0' && text[i] <= '9');

        if (hit) {
            out.append(tok);
            if (next_is_digit) { out.push_back(' '); }
            continue;
        }

        std::vector<std::string> resolved;
        resolve_single_english_token(tok, known_en_words, resolved);
        if (resolved.empty()) {
            out.append(tok);
            continue;
        }

        // Add gentle spacing around multi-token English expansions when glued directly to non-ASCII text
        // (e.g. "玩VRChat和" -> "玩 v r chat 和") so Kokoro tokenizes each English piece cleanly.
        const bool prev_non_space = !out.empty() && out.back() != ' ' && out.back() != '\t' && out.back() != '\n';
        const bool prev_non_ascii = prev_non_space && (static_cast<unsigned char>(out.back()) >= 0x80u);
        if (prev_non_ascii) { out.push_back(' '); }

        for (std::size_t k = 0; k < resolved.size(); ++k) {
            if (k > 0) { out.push_back(' '); }
            out.append(resolved[k]);
        }

        const bool next_non_ascii = (i < text.size() && static_cast<unsigned char>(text[i]) >= 0x80u);
        if (next_non_ascii || next_is_digit) { out.push_back(' '); }
    }

    return out;
}

SherpaTtsFamily classify_sherpa_tts_id(std::string_view model_id) noexcept
{
    const std::string lo = core::text::to_lower_ascii(model_id);
    if (lo.find("supertonic") != std::string::npos) { return SherpaTtsFamily::supertonic; }
    if (lo.find("kokoro") != std::string::npos)     { return SherpaTtsFamily::kokoro; }
    if (lo.find("zipvoice") != std::string::npos)   { return SherpaTtsFamily::zipvoice; }
    if (lo.find("pocket") != std::string::npos)     { return SherpaTtsFamily::pocket; }
    if (lo.find("matcha") != std::string::npos)     { return SherpaTtsFamily::matcha; }
    if (lo.find("vits") != std::string::npos || lo.find("piper") != std::string::npos ||
        lo.find("mms") != std::string::npos || lo.find("melo") != std::string::npos) {
        return SherpaTtsFamily::vits;
    }
    return SherpaTtsFamily::unknown;
}

std::string_view normalize_supertonic_lang(std::string_view iso_code) noexcept
{
    static constexpr std::array<std::string_view, 31> k_supported{
        "en", "ko", "ja", "ar", "bg", "cs", "da", "de", "el", "es", "et",
        "fi", "fr", "hi", "hr", "hu", "id", "it", "lt", "lv", "nl", "pl",
        "pt", "ro", "ru", "sk", "sl", "sv", "tr", "uk", "vi",
    };
    for (const std::string_view s : k_supported) {
        if (iso_code == s) { return s; }
    }
    return {};
}

std::vector<std::string> build_sherpa_tts_voice_labels(SherpaTtsFamily family, int num_speakers)
{
    const int n = std::clamp(num_speakers, 1, 256);
    std::vector<std::string> out;
    out.reserve(static_cast<std::size_t>(n));

    if (family == SherpaTtsFamily::supertonic) {
        static constexpr std::array<std::string_view, 10> k_st_names{
            "F1 (Female 1)", "F2 (Female 2)", "F3 (Female 3)", "F4 (Female 4)", "F5 (Female 5)",
            "M1 (Male 1)",   "M2 (Male 2)",   "M3 (Male 3)",   "M4 (Male 4)",   "M5 (Male 5)",
        };
        for (int i = 0; i < n; ++i) {
            if (i < static_cast<int>(k_st_names.size())) {
                out.push_back(std::format("{}: {}", i, k_st_names[static_cast<std::size_t>(i)]));
            } else {
                out.push_back(std::format("{}: Style {}", i, i));
            }
        }
        return out;
    }

    if (family == SherpaTtsFamily::kokoro && n == 103) {
        for (int i = 0; i < n; ++i) {
            if (i == 0) { out.emplace_back("0: af_maple (EN Female)"); }
            else if (i == 1) { out.emplace_back("1: af_sol (EN Female)"); }
            else if (i == 2) { out.emplace_back("2: bf_vale (UK Female)"); }
            else if (i <= 57) { out.push_back(std::format("{}: zf_{} (ZH Female)", i, i - 2)); }
            else { out.push_back(std::format("{}: zm_{} (ZH Male)", i, i - 57)); }
        }
        return out;
    }

    if (family == SherpaTtsFamily::kokoro && n == 53) {
        static constexpr std::array<std::string_view, 53> k_k10_names{
            "af_alloy (EN-US F)",   "af_aoede (EN-US F)",   "af_bella (EN-US F)",   "af_heart (EN-US F)",
            "af_jessica (EN-US F)", "af_kore (EN-US F)",    "af_nicole (EN-US F)",  "af_nova (EN-US F)",
            "af_river (EN-US F)",   "af_sarah (EN-US F)",   "af_sky (EN-US F)",     "am_adam (EN-US M)",
            "am_echo (EN-US M)",    "am_eric (EN-US M)",    "am_fenrir (EN-US M)",  "am_liam (EN-US M)",
            "am_michael (EN-US M)", "am_onyx (EN-US M)",    "am_puck (EN-US M)",    "am_santa (EN-US M)",
            "bf_alice (EN-UK F)",   "bf_emma (EN-UK F)",    "bf_isabella (EN-UK F)","bf_lily (EN-UK F)",
            "bm_daniel (EN-UK M)",  "bm_fable (EN-UK M)",   "bm_george (EN-UK M)",  "bm_lewis (EN-UK M)",
            "ef_dora (ES F)",       "em_alex (ES M)",       "ff_siwis (FR F)",      "hf_alpha (HI F)",
            "hf_beta (HI F)",       "hm_omega (HI M)",      "hm_psi (HI M)",        "if_sara (IT F)",
            "im_nicola (IT M)",     "jf_alpha (JA F)",      "jf_gongitsune (JA F)", "jf_nezumi (JA F)",
            "jf_tebukuro (JA F)",   "jm_kumo (JA M)",       "pf_dora (PT F)",       "pm_alex (PT M)",
            "pm_santa (PT M)",      "zf_xiaobei (ZH F)",    "zf_xiaoni (ZH F)",     "zf_xiaoxiao (ZH F)",
            "zf_xiaoyi (ZH F)",     "zm_yunjian (ZH M)",    "zm_yunxi (ZH M)",      "zm_yunxia (ZH M)",
            "zm_yunyang (ZH M)",
        };
        for (int i = 0; i < n; ++i) {
            out.push_back(std::format("{}: {}", i, k_k10_names[static_cast<std::size_t>(i)]));
        }
        return out;
    }

    for (int i = 0; i < n; ++i) {
        out.push_back(std::format("{}: Speaker {}", i, i));
    }
    return out;
}

SherpaTtsEngine::~SherpaTtsEngine()
{
    unload_model();
}

bool SherpaTtsEngine::load_model(std::string_view sherpa_dll_path,
                                 std::string_view model_dir,
                                 std::string_view model_id,
                                 int              n_threads,
                                 float            silence_scale,
                                 std::string*     err_out)
{
    const std::lock_guard load_lock{load_mu_};
    const SherpaTtsFamily fam = classify_sherpa_tts_id(model_id);
    if (fam == SherpaTtsFamily::unknown) {
        if (err_out) { *err_out = "Unsupported Sherpa-ONNX TTS model family: " + std::string{model_id}; }
        return false;
    }

    const int eff_threads = std::clamp(n_threads, 1, 8);
    const float eff_sil   = std::clamp(silence_scale, 0.0f, 1.0f);
    if (loaded_.load(std::memory_order_acquire) &&
        model_dir_ == model_dir &&
        model_id_ == model_id &&
        loaded_threads_ == eff_threads &&
        std::abs(loaded_silence_scale_ - eff_sil) < 0.01f) {
        return true;
    }

    struct LoadingGuard {
        std::atomic<bool>& flag;
        explicit LoadingGuard(std::atomic<bool>& f) noexcept : flag{f} { flag.store(true, std::memory_order_release); }
        ~LoadingGuard() { flag.store(false, std::memory_order_release); }
    } loading_guard{loading_};

    // Release any previous handle before creating the new TTS instance.
    {
        asr::SherpaTtsApi api{};
        const void*       old = nullptr;
        {
            const std::lock_guard lock{mu_};
            loaded_.store(false, std::memory_order_release);
            old = std::exchange(tts_, nullptr);
        }
        if (old != nullptr && asr::acquire_sherpa_tts_api(sherpa_dll_path, api, nullptr) && api.destroy_tts) {
            api.destroy_tts(old);
        }
    }

    asr::SherpaTtsApi api{};
    if (!asr::acquire_sherpa_tts_api(sherpa_dll_path, api, err_out)) {
        return false;
    }

    const std::string fsts     = join_files_by_pattern(model_dir, {}, ".fst");
    const std::string data_dir = find_dir_named(model_dir, "espeak-ng-data");
    const std::string dict_dir = find_dir_named(model_dir, "dict");

    SherpaOnnxOfflineTtsConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.model.num_threads = eff_threads;
    cfg.model.provider    = "cpu";
    cfg.model.debug       = 0;
    cfg.rule_fsts         = fsts.empty() ? nullptr : fsts.c_str();
    cfg.max_num_sentences = 1;
    cfg.silence_scale     = eff_sil;

    // Keep backing std::strings alive across `api.create_tts(&cfg)`.
    std::string s1, s2, s3, s4, s5, s6, s7;

    switch (fam) {
    case SherpaTtsFamily::supertonic: {
        s1 = find_file_matching(model_dir, "duration_predictor", ".onnx");
        s2 = find_file_matching(model_dir, "text_encoder", ".onnx");
        s3 = find_file_matching(model_dir, "vector_estimator", ".onnx");
        s4 = find_file_matching(model_dir, "vocoder", ".onnx");
        s5 = find_file_matching(model_dir, "tts", ".json", {});
        s6 = find_file_matching(model_dir, "unicode_indexer", ".bin", {});
        s7 = find_file_matching(model_dir, "voice", ".bin", {});
        if (s1.empty() || s2.empty() || s3.empty() || s4.empty() || s5.empty() || s6.empty() || s7.empty()) {
            if (err_out) { *err_out = "Incomplete Supertonic TTS model files in " + std::string{model_dir}; }
            return false;
        }
        cfg.model.supertonic.duration_predictor = s1.c_str();
        cfg.model.supertonic.text_encoder       = s2.c_str();
        cfg.model.supertonic.vector_estimator   = s3.c_str();
        cfg.model.supertonic.vocoder            = s4.c_str();
        cfg.model.supertonic.tts_json           = s5.c_str();
        cfg.model.supertonic.unicode_indexer    = s6.c_str();
        cfg.model.supertonic.voice_style        = s7.c_str();
        break;
    }
    case SherpaTtsFamily::kokoro: {
        s1 = find_file_matching(model_dir, "model", ".onnx");
        s2 = find_file_matching(model_dir, "voices", ".bin", {});
        s3 = find_file_matching(model_dir, "tokens", ".txt", {});
        s4 = join_files_by_pattern(model_dir, "lexicon", ".txt");
        if (s1.empty() || s2.empty() || s3.empty()) {
            if (err_out) { *err_out = "Incomplete Kokoro TTS model files in " + std::string{model_dir}; }
            return false;
        }
        cfg.model.kokoro.model        = s1.c_str();
        cfg.model.kokoro.voices       = s2.c_str();
        cfg.model.kokoro.tokens       = s3.c_str();
        cfg.model.kokoro.lexicon      = s4.empty() ? nullptr : s4.c_str();
        cfg.model.kokoro.data_dir     = s4.empty() && !data_dir.empty() ? data_dir.c_str() : nullptr;
        cfg.model.kokoro.dict_dir     = dict_dir.empty() ? nullptr : dict_dir.c_str();
        cfg.model.kokoro.length_scale = 1.0f;
        break;
    }
    case SherpaTtsFamily::vits: {
        s1 = find_file_matching(model_dir, {}, ".onnx");
        s2 = find_file_matching(model_dir, "tokens", ".txt", {});
        s3 = join_files_by_pattern(model_dir, "lexicon", ".txt");
        if (s1.empty() || s2.empty()) {
            if (err_out) { *err_out = "Incomplete VITS TTS model files in " + std::string{model_dir}; }
            return false;
        }
        cfg.model.vits.model         = s1.c_str();
        cfg.model.vits.tokens        = s2.c_str();
        cfg.model.vits.lexicon       = s3.empty() ? nullptr : s3.c_str();
        cfg.model.vits.data_dir      = data_dir.empty() ? nullptr : data_dir.c_str();
        cfg.model.vits.dict_dir      = dict_dir.empty() ? nullptr : dict_dir.c_str();
        cfg.model.vits.noise_scale   = 0.667f;
        cfg.model.vits.noise_scale_w = 0.8f;
        cfg.model.vits.length_scale  = 1.0f;
        break;
    }
    case SherpaTtsFamily::matcha: {
        s1 = find_file_matching(model_dir, "model", ".onnx");
        s2 = find_file_matching(model_dir, "vocos", ".onnx");
        s3 = find_file_matching(model_dir, "tokens", ".txt", {});
        s4 = join_files_by_pattern(model_dir, "lexicon", ".txt");
        if (s1.empty() || s2.empty() || s3.empty()) {
            if (err_out) { *err_out = "Incomplete Matcha TTS model files in " + std::string{model_dir}; }
            return false;
        }
        cfg.model.matcha.acoustic_model = s1.c_str();
        cfg.model.matcha.vocoder        = s2.c_str();
        cfg.model.matcha.tokens         = s3.c_str();
        cfg.model.matcha.lexicon        = s4.empty() ? nullptr : s4.c_str();
        cfg.model.matcha.data_dir       = data_dir.empty() ? nullptr : data_dir.c_str();
        cfg.model.matcha.dict_dir       = dict_dir.empty() ? nullptr : dict_dir.c_str();
        cfg.model.matcha.noise_scale    = 0.667f;
        cfg.model.matcha.length_scale   = 1.0f;
        break;
    }
    case SherpaTtsFamily::pocket: {
        s1 = find_file_matching(model_dir, "lm_flow", ".onnx");
        s2 = find_file_matching(model_dir, "lm_main", ".onnx");
        s3 = find_file_matching(model_dir, "encoder", ".onnx");
        s4 = find_file_matching(model_dir, "decoder", ".onnx");
        s5 = find_file_matching(model_dir, "text_conditioner", ".onnx");
        s6 = find_file_matching(model_dir, "vocab", ".json", {});
        s7 = find_file_matching(model_dir, "token_scores", ".json", {});
        if (s1.empty() || s2.empty() || s3.empty() || s4.empty() || s5.empty() || s6.empty() || s7.empty()) {
            if (err_out) { *err_out = "Incomplete Pocket TTS model files in " + std::string{model_dir}; }
            return false;
        }
        cfg.model.pocket.lm_flow                        = s1.c_str();
        cfg.model.pocket.lm_main                        = s2.c_str();
        cfg.model.pocket.encoder                        = s3.c_str();
        cfg.model.pocket.decoder                        = s4.c_str();
        cfg.model.pocket.text_conditioner               = s5.c_str();
        cfg.model.pocket.vocab_json                     = s6.c_str();
        cfg.model.pocket.token_scores_json              = s7.c_str();
        cfg.model.pocket.voice_embedding_cache_capacity = 8;
        break;
    }
    case SherpaTtsFamily::zipvoice: {
        s1 = find_file_matching(model_dir, "tokens", ".txt", {});
        s2 = find_file_matching(model_dir, "encoder", ".onnx");
        s3 = find_file_matching(model_dir, "decoder", ".onnx");
        s4 = find_file_matching(model_dir, "vocos", ".onnx");
        if (s4.empty()) { s4 = find_file_matching(model_dir, "vocoder", ".onnx"); }
        s5 = join_files_by_pattern(model_dir, "lexicon", ".txt");
        if (s1.empty() || s2.empty() || s3.empty() || s4.empty()) {
            if (err_out) { *err_out = "Incomplete ZipVoice TTS model files in " + std::string{model_dir}; }
            return false;
        }
        cfg.model.zipvoice.tokens         = s1.c_str();
        cfg.model.zipvoice.encoder        = s2.c_str();
        cfg.model.zipvoice.decoder        = s3.c_str();
        cfg.model.zipvoice.vocoder        = s4.c_str();
        cfg.model.zipvoice.lexicon        = s5.empty() ? nullptr : s5.c_str();
        cfg.model.zipvoice.data_dir       = data_dir.empty() ? nullptr : data_dir.c_str();
        cfg.model.zipvoice.feat_scale     = 0.1f;
        cfg.model.zipvoice.t_shift        = 0.5f;
        cfg.model.zipvoice.target_rms     = 0.1f;
        cfg.model.zipvoice.guidance_scale = 1.0f;
        break;
    }
    default:
        return false;
    }

    const void* next = api.create_tts(&cfg);
    if (next == nullptr) {
        if (err_out) {
            *err_out = std::format("SherpaOnnxCreateOfflineTts failed for {} (ensure full TTS Sherpa runtime is installed)",
                                   model_id);
        }
        return false;
    }

    // Load English lexicon word set for lexicon-based models so English OOV words
    // (like "VRChat", "DeepSeek", "OpenAI", "GPU", "RTX") are automatically resolved
    // instead of silently skipped by Sherpa-ONNX v2+.
    std::string lexicon_csv;
    if (fam == SherpaTtsFamily::kokoro)        { lexicon_csv = s4; }
    else if (fam == SherpaTtsFamily::vits)     { lexicon_csv = s3; }
    else if (fam == SherpaTtsFamily::matcha)   { lexicon_csv = s4; }
    else if (fam == SherpaTtsFamily::zipvoice) { lexicon_csv = s5; }
    std::unordered_set<std::string> en_words = load_ascii_lexicon_words(lexicon_csv);

    const int sr   = api.sample_rate(next);
    const int nspk = std::max(1, static_cast<int>(api.num_speakers(next)));
    {
        const std::lock_guard lock{mu_};
        tts_                   = next;
        known_en_words_        = std::move(en_words);
        {
            const std::lock_guard mlock{meta_mu_};
            model_id_  = std::string{model_id};
            model_dir_ = std::string{model_dir};
        }
        loaded_threads_        = eff_threads;
        loaded_silence_scale_  = eff_sil;
        family_.store(fam, std::memory_order_release);
        sample_rate_.store(sr, std::memory_order_release);
        num_speakers_.store(nspk, std::memory_order_release);
        loaded_.store(true, std::memory_order_release);
    }
    core::log::info("TTS", "Sherpa-ONNX TTS ready ({}, {} Hz, {} voices, threads={}, en_lex={})",
                    model_id, sr, nspk, eff_threads, known_en_words_.size());
    return true;
}

void SherpaTtsEngine::unload_model()
{
    const std::lock_guard load_lock{load_mu_};
    const void*           old = nullptr;
    {
        const std::lock_guard lock{mu_};
        loaded_.store(false, std::memory_order_release);
        old = std::exchange(tts_, nullptr);
        known_en_words_.clear();
        {
            const std::lock_guard mlock{meta_mu_};
            model_id_.clear();
            model_dir_.clear();
        }
        num_speakers_.store(0, std::memory_order_release);
        sample_rate_.store(0, std::memory_order_release);
        family_.store(SherpaTtsFamily::unknown, std::memory_order_release);
    }
    if (old != nullptr) {
        // Use current loaded DLL API if still mounted; ignore if already unloaded.
        asr::SherpaTtsApi api{};
        if (asr::acquire_sherpa_tts_api({}, api, nullptr) && api.destroy_tts) {
            api.destroy_tts(old);
        }
    }
}

std::string SherpaTtsEngine::loaded_model_id() const
{
    const std::lock_guard lock{meta_mu_};
    return model_id_;
}

std::string SherpaTtsEngine::loaded_model_dir() const
{
    const std::lock_guard lock{meta_mu_};
    return model_dir_;
}

std::vector<std::string> SherpaTtsEngine::voice_labels() const
{
    if (!loaded_.load(std::memory_order_acquire)) { return {}; }
    return build_sherpa_tts_voice_labels(family_.load(std::memory_order_acquire),
                                         num_speakers_.load(std::memory_order_acquire));
}

bool SherpaTtsEngine::synthesize_streaming(
    std::string_view                                                  text,
    std::string_view                                                  lang_code,
    int                                                               speaker_id,
    float                                                             speed,
    float                                                             silence_scale,
    int                                                               flow_steps,
    std::string_view                                                  ref_wav_path,
    std::string_view                                                  ref_text,
    const std::function<bool(std::vector<std::int16_t> pcm, int sr)>& on_chunk,
    const std::atomic<bool>*                                          cancel_flag,
    std::string&                                                      err_out,
    SherpaSynthStats*                                                 stats_out)
{
    if (stats_out) { *stats_out = SherpaSynthStats{}; }

    const std::lock_guard lock{mu_};
    if (!loaded_.load(std::memory_order_acquire) || tts_ == nullptr) {
        err_out = "Sherpa-ONNX TTS model is not loaded";
        return false;
    }

    asr::SherpaTtsApi api{};
    if (!asr::acquire_sherpa_tts_api({}, api, &err_out)) {
        return false;
    }

    const SherpaTtsFamily fam = family_.load(std::memory_order_acquire);
    const int nspk            = std::max(1, num_speakers_.load(std::memory_order_acquire));
    const int sid             = std::clamp(speaker_id, 0, nspk - 1);
    const int expected_sr     = sample_rate_.load(std::memory_order_acquire);

    SherpaOnnxGenerationConfig gcfg{};
    std::memset(&gcfg, 0, sizeof(gcfg));
    gcfg.silence_scale = std::clamp(silence_scale, 0.0f, 1.0f);
    gcfg.speed         = std::clamp(speed, 0.5f, 2.0f);
    gcfg.sid           = sid;
    if (flow_steps > 0) { gcfg.num_steps = std::clamp(flow_steps, 1, 32); }

    std::string extra_json;
    if (fam == SherpaTtsFamily::supertonic) {
        const std::string_view st_lang = normalize_supertonic_lang(lang_code);
        if (st_lang.empty()) {
            if (lang_code == "zh" || lang_code == "zh-tw") {
                err_out = std::format("Supertonic 3 does not support '{}' - install a Chinese Sherpa TTS model (Piper XiaoYa / Kokoro).",
                                      lang_code);
            } else if (lang_code == "th") {
                err_out = "Supertonic 3 does not support 'th' - install Meta MMS Thai TTS in Models -> Local Voice / TTS Models.";
            } else {
                err_out = std::format("Supertonic 3 does not support '{}' - choose a compatible TTS model in Models -> Local Voice / TTS Models.",
                                      lang_code);
            }
            return false;
        }
        core::Json ej = core::Json::object();
        ej.set("lang", std::string{st_lang});
        extra_json = ej.dump();
        gcfg.extra = extra_json.c_str();
    }

    std::vector<float> ref_samples;
    int                ref_sr = 0;
    std::string        ref_txt_copy;
    if (fam == SherpaTtsFamily::pocket || fam == SherpaTtsFamily::zipvoice) {
        if (!load_wav_mono_float(ref_wav_path, ref_samples, ref_sr)) {
            err_out = "This voice-cloning TTS model requires a valid PCM WAV Reference Audio file in Custom TTS settings.";
            return false;
        }
        gcfg.reference_audio       = ref_samples.data();
        gcfg.reference_audio_len   = static_cast<int32_t>(ref_samples.size());
        gcfg.reference_sample_rate = static_cast<int32_t>(ref_sr);
        if (!ref_text.empty()) {
            ref_txt_copy        = std::string{ref_text};
            gcfg.reference_text = ref_txt_copy.c_str();
        }
    }

    std::string text_str{core::text::trim(text)};
    if (text_str.empty()) {
        err_out = "Empty text for Sherpa-ONNX TTS";
        return false;
    }
    if (!known_en_words_.empty()) {
        text_str = resolve_lexicon_oov_text(text_str, known_en_words_);
    }

    struct StreamCtx {
        const std::function<bool(std::vector<std::int16_t>, int)>* on_chunk;
        const std::atomic<bool>*                                   cancel_flag;
        int                                                        sr;
        std::chrono::steady_clock::time_point                      t0;
        float                                                      dc_x_prev{0.0f};
        float                                                      dc_y_prev{0.0f};
        double                                                     ttfa_ms{0.0};
        std::size_t                                                total_samples{0};
        int                                                        chunks{0};
        bool                                                       cancelled{false};

        std::vector<std::int16_t> convert(const float* samples, int32_t n)
        {
            std::vector<std::int16_t> pcm;
            pcm.resize(static_cast<std::size_t>(n));
            // 1-pole DC blocker (~30 Hz cutoff at 24 kHz) + smooth soft-knee limiter above 0.92
            // (asymptotic ceiling 0.985 / -0.13 dBFS) so even ultra-fast low-step flow synthesis
            // never hard-clips to full-scale int16.
            constexpr float k_dc_pole = 0.992f;
            for (int32_t i = 0; i < n; ++i) {
                float x   = std::isfinite(samples[i]) ? samples[i] : 0.0f;
                float y   = x - dc_x_prev + k_dc_pole * dc_y_prev;
                dc_x_prev = x;
                dc_y_prev = y;
                const float ay = std::abs(y);
                if (ay > 0.92f) {
                    const float excess = ay - 0.92f;
                    const float shaped = 0.92f + 0.065f * std::tanh(excess / 0.065f);
                    y                  = (y < 0.0f) ? -shaped : shaped;
                }
                y = std::clamp(y, -0.99f, 0.99f);
                pcm[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(std::lround(y * 32767.0f));
            }
            return pcm;
        }
    } sctx{&on_chunk, cancel_flag, expected_sr, std::chrono::steady_clock::now()};

    // Split multi-sentence text into sentence chunks for model families (e.g. Supertonic) that
    // otherwise batch short multi-sentence utterances into a single diffusion pass. Merging short
    // fragments (< 10 UTF-8 chars) avoids unnatural splits on abbreviations ("Dr.", "No!").
    auto split_sentences_for_streaming = [](std::string_view input) -> std::vector<std::string> {
        std::vector<std::string> raw;
        std::size_t              start = 0;
        const std::size_t        len   = input.size();
        for (std::size_t i = 0; i < len; ) {
            const unsigned char c = static_cast<unsigned char>(input[i]);
            bool                is_end = false;
            std::size_t         adv    = 1;
            if (c == '\n') {
                is_end = true;
            } else if (c == '.' || c == '!' || c == '?') {
                // Consume runs like "..." or "?!"
                while (i + adv < len &&
                       (input[i + adv] == '.' || input[i + adv] == '!' || input[i + adv] == '?')) {
                    ++adv;
                }
                // Split only if followed by whitespace, quote+whitespace, or end of string.
                const std::size_t after = i + adv;
                if (after >= len || input[after] == ' ' || input[after] == '\t' || input[after] == '\n' ||
                    input[after] == '\r') {
                    is_end = true;
                }
            } else if (c == 0xE3 && i + 2 < len &&
                       static_cast<unsigned char>(input[i + 1]) == 0x80 &&
                       static_cast<unsigned char>(input[i + 2]) == 0x82) {
                // CJK full stop '。' (U+3002)
                is_end = true;
                adv    = 3;
            } else if (c == 0xEF && i + 2 < len &&
                       static_cast<unsigned char>(input[i + 1]) == 0xBC &&
                       (static_cast<unsigned char>(input[i + 2]) == 0x81 ||
                        static_cast<unsigned char>(input[i + 2]) == 0x9F)) {
                // Fullwidth '！' (U+FF01) or '？' (U+FF1F)
                is_end = true;
                adv    = 3;
            }
            if (is_end) {
                const std::string seg{core::text::trim(input.substr(start, (i + adv) - start))};
                if (!seg.empty()) { raw.push_back(seg); }
                i += adv;
                while (i < len && (input[i] == ' ' || input[i] == '\t' || input[i] == '\r' || input[i] == '\n')) {
                    ++i;
                }
                start = i;
            } else {
                ++i;
            }
        }
        if (start < len) {
            const std::string tail{core::text::trim(input.substr(start))};
            if (!tail.empty()) { raw.push_back(tail); }
        }
        if (raw.size() <= 1) { return raw; }

        std::vector<std::string> merged;
        for (auto& seg : raw) {
            if (!merged.empty() &&
                (core::text::utf8_char_count(merged.back()) < 10 || core::text::utf8_char_count(seg) < 10)) {
                if (!merged.back().empty() && static_cast<unsigned char>(merged.back().back()) < 0x80) {
                    merged.back().push_back(' ');
                }
                merged.back() += seg;
            } else {
                merged.push_back(std::move(seg));
            }
        }
        return merged;
    };

    auto progress_cb = [](const float* samples, int32_t n, float /*progress*/, void* arg) -> int32_t {
        auto* ctx = static_cast<StreamCtx*>(arg);
        if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) {
            ctx->cancelled = true;
            return 0;
        }
        if (samples != nullptr && n > 0 && ctx->sr > 0) {
            if (ctx->chunks == 0) {
                ctx->ttfa_ms = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - ctx->t0)
                                   .count();
            }
            ++ctx->chunks;
            ctx->total_samples += static_cast<std::size_t>(n);
            if (ctx->on_chunk && *ctx->on_chunk) {
                if (!(*ctx->on_chunk)(ctx->convert(samples, n), ctx->sr)) {
                    ctx->cancelled = true;
                    return 0;
                }
            }
        }
        return (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) ? 0 : 1;
    };

    using CbType = int32_t (*)(const float*, int32_t, float, void*);
    CbType cb_ptr = static_cast<CbType>(progress_cb);

    std::vector<std::string> segments;
    if (fam == SherpaTtsFamily::supertonic) {
        segments = split_sentences_for_streaming(text_str);
    }
    if (segments.empty()) {
        segments.push_back(text_str);
    }

    int final_sr = expected_sr;
    for (const std::string& seg : segments) {
        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
            sctx.cancelled = true;
            break;
        }
        const int chunks_before = sctx.chunks;
        const auto* audio = static_cast<const SherpaOnnxGeneratedAudio*>(
            api.generate_with_config(tts_, seg.c_str(), &gcfg,
                                     reinterpret_cast<void*>(cb_ptr), &sctx));

        if (sctx.cancelled) {
            if (audio != nullptr) { api.destroy_audio(audio); }
            return false;
        }

        // Fallback: if a model family did not fire the incremental callback for this segment, emit its buffer once.
        if (sctx.chunks == chunks_before) {
            if (audio != nullptr && audio->samples != nullptr && audio->n > 0 && audio->sample_rate > 0) {
                final_sr = audio->sample_rate;
                if (sctx.chunks == 0) {
                    sctx.ttfa_ms = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - sctx.t0)
                                       .count();
                }
                ++sctx.chunks;
                sctx.total_samples += static_cast<std::size_t>(audio->n);
                if (on_chunk && !on_chunk(sctx.convert(audio->samples, audio->n), final_sr)) {
                    sctx.cancelled = true;
                    api.destroy_audio(audio);
                    return false;
                }
            }
        } else if (audio != nullptr && audio->sample_rate > 0) {
            final_sr = audio->sample_rate;
        }

        if (audio != nullptr) { api.destroy_audio(audio); }
    }

    const double total_ms = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - sctx.t0)
                                .count();

    if (sctx.cancelled) {
        return false;
    }
    if (sctx.total_samples == 0) {
        err_out = "Sherpa-ONNX TTS generated empty audio for input text";
        return false;
    }
    if (stats_out) {
        stats_out->ttfa_ms  = sctx.ttfa_ms;
        stats_out->total_ms = total_ms;
        stats_out->audio_s  = (final_sr > 0)
            ? (static_cast<double>(sctx.total_samples) / static_cast<double>(final_sr))
            : 0.0;
        stats_out->chunks   = sctx.chunks;
    }
    return true;
}

bool SherpaTtsEngine::synthesize(std::string_view           text,
                                 std::string_view           lang_code,
                                 int                        speaker_id,
                                 float                      speed,
                                 float                      silence_scale,
                                 int                        flow_steps,
                                 std::string_view           ref_wav_path,
                                 std::string_view           ref_text,
                                 std::vector<std::int16_t>& pcm_out,
                                 int&                       sr_out,
                                 std::string&               err_out,
                                 SherpaSynthStats*          stats_out)
{
    pcm_out.clear();
    sr_out = 0;
    return synthesize_streaming(
        text, lang_code, speaker_id, speed, silence_scale, flow_steps, ref_wav_path, ref_text,
        [&](std::vector<std::int16_t> chunk, int sr) -> bool {
            sr_out = sr;
            pcm_out.insert(pcm_out.end(), chunk.begin(), chunk.end());
            return true;
        },
        nullptr, err_out, stats_out) && !pcm_out.empty();
}

} // namespace vrctt::audio
