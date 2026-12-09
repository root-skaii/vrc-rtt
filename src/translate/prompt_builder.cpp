#include "translate/prompt_builder.hpp"

#include "core/languages.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <format>

namespace vrctt::translate {

namespace {

std::string strip_think_blocks(std::string_view s)
{
    std::string out{s};
    for (;;) {
        const auto a = out.find("<think>");
        if (a == std::string::npos) { break; }
        const auto b = out.find("</think>", a);
        if (b == std::string::npos) {
            out.erase(a);
            break;
        }
        out.erase(a, (b + 8) - a);
    }
    return out;
}

// Strips PLaMo 3 reserved sentinel prefixes and validates UTF-8 so template rendering never raises.
std::string sanitize_plamo_text(std::string_view s)
{
    std::string out = core::text::sanitize_utf8(s);
    for (;;) {
        const std::size_t pos = out.find("<|plamo:");
        if (pos == std::string::npos) { break; }
        out.erase(pos, 8);
    }
    return out;
}

std::string register_instruction(core::TonePreset t, std::string_view dst_code)
{
    if (dst_code == "ja") {
        switch (t) {
        case core::TonePreset::casual:
            return "STRICTLY use natural casual spoken Japanese (タメ口 / friend tone), avoiding polite です・ます even if the input sounds polite.";
        case core::TonePreset::polite:
            return "STRICTLY use polite, respectful spoken Japanese (です・ます / 丁寧語) suitable for strangers; soften any casual slang or blunt words into polite phrasing.";
        case core::TonePreset::match:
            return "Match the speaker's apparent politeness and formality level naturally (casual input -> タメ口, polite input -> です・ます).";
        case core::TonePreset::easy_ja:
            return "STRICTLY use simple, short, clear everyday Japanese (やさしい日本語: short basic sentences, common beginner words, polite です・ます); remove slang, filler words, and idioms.";
        }
    } else if (dst_code == "zh" || dst_code == "zh-tw") {
        switch (t) {
        case core::TonePreset::casual:
            return "STRICTLY use relaxed, casual, friend-like spoken Chinese (colloquial everyday words, 你, friendly tone) even if the input sounds formal.";
        case core::TonePreset::polite:
            return "STRICTLY use polite, courteous, respectful spoken Chinese suitable for strangers (e.g. 您, 请问, 不好意思, 方便的话); replace casual slang like 'bro/dude' with polite address.";
        case core::TonePreset::match:
            return "Match the speaker's own politeness and formality level naturally (keep casual input casual, keep formal input polite).";
        case core::TonePreset::easy_ja:
            return "STRICTLY use very simple, short, plain everyday Chinese words that a beginner immediately understands; strip slang, idioms, and filler words into short basic sentences.";
        }
    } else if (dst_code == "ko") {
        switch (t) {
        case core::TonePreset::casual:
            return "STRICTLY use casual friendly spoken Korean (반말 / close-friend tone), even if the input sounds formal.";
        case core::TonePreset::polite:
            return "STRICTLY use polite, respectful spoken Korean (해요체 / 존댓말) suitable for strangers; soften casual slang into polite phrasing.";
        case core::TonePreset::match:
            return "Match the speaker's own politeness and formality level naturally (casual input -> 반말, polite input -> 해요체).";
        case core::TonePreset::easy_ja:
            return "STRICTLY use very simple, short, clear everyday Korean (해요체) with basic vocabulary; remove slang, idioms, and filler words.";
        }
    } else if (dst_code == "ru") {
        switch (t) {
        case core::TonePreset::casual:
            return "STRICTLY use relaxed, friendly, casual spoken phrasing (informal ты, everyday colloquial tone) even if the input sounds formal.";
        case core::TonePreset::polite:
            return "STRICTLY use polite, respectful, courteous spoken phrasing (formal Вы, polite requests) suitable for strangers; soften casual slang.";
        case core::TonePreset::match:
            return "Match the speaker's own politeness and formality level naturally.";
        case core::TonePreset::easy_ja:
            return "STRICTLY use very simple, short, clear everyday words; remove slang, idioms, and filler words into plain basic sentences.";
        }
    }

    switch (t) {
    case core::TonePreset::casual:
        return "STRICTLY use relaxed, friendly, casual spoken phrasing (close-friend tone, informal contractions/colloquialisms) even if the input sounds formal.";
    case core::TonePreset::polite:
        return "STRICTLY use polite, courteous, respectful spoken phrasing suitable for strangers; soften or replace casual slang and blunt wording.";
    case core::TonePreset::match:
        return "Match the speaker's own politeness and formality level naturally (keep casual input casual, keep formal input polite).";
    case core::TonePreset::easy_ja:
        return "STRICTLY use very simple, short, clear everyday words that anyone can immediately understand; remove slang, idioms, and filler words into plain basic sentences.";
    }
    return "Match the speaker's own politeness and formality level naturally.";
}

const char* tone_user_label(core::TonePreset t) noexcept
{
    switch (t) {
    case core::TonePreset::casual:  return "casual, friendly spoken";
    case core::TonePreset::polite:  return "polite, respectful spoken";
    case core::TonePreset::match:   return "natural spoken (matching the speaker's politeness)";
    case core::TonePreset::easy_ja: return "very simple, short, plain everyday";
    }
    return "natural spoken";
}

const char* style_rule_for_tone(core::TonePreset t) noexcept
{
    switch (t) {
    case core::TonePreset::casual:
        return "2. Keep the translation relaxed, colloquial, and natural for friends chatting in voice chat.\n";
    case core::TonePreset::polite:
        return "2. Rewrite any slang, blunt phrasing, or overly familiar address into polite, respectful speech suitable for strangers.\n";
    case core::TonePreset::easy_ja:
        return "2. Simplify all slang, idioms, and filler words into short, easy-to-understand everyday phrasing.\n";
    case core::TonePreset::match:
    default:
        return "2. Preserve the speaker's colloquial nuance, politeness level, and emotion naturally for live voice chat.\n";
    }
}

const char* gender_instruction(core::SpeakerGender g) noexcept
{
    switch (g) {
    case core::SpeakerGender::neutral: return "Gender-neutral phrasing unless clear from context.";
    case core::SpeakerGender::male:    return "The user speaks as male (use masculine grammatical agreement and natural male nuance in the target language when applicable).";
    case core::SpeakerGender::female:  return "The user speaks as female (use feminine grammatical agreement and natural female nuance in the target language when applicable).";
    }
    return "";
}

} // namespace

core::Json build_chat_messages(const TranslationRequest& req,
                                 const core::Settings&     settings,
                                 const core::Glossary&     glossary,
                                 bool                      compact_for_small_local)
{
    const auto& my_lang  = core::find_language(settings.my_language);
    const auto& tgt_lang = core::find_language(settings.target_language);
    const bool  outgoing = (req.dir == core::UtteranceDirection::outgoing_ru_to_ja);
    const auto& src_lang = outgoing
        ? my_lang
        : (!req.source_lang_override.empty() ? core::find_language(req.source_lang_override) : tgt_lang);
    const auto& dst_lang = outgoing ? tgt_lang : my_lang;

    const bool want_check = !compact_for_small_local && settings.show_back_check && outgoing;

    std::string sys;
    if (settings.use_custom_prompt && !core::text::trim(settings.custom_system_prompt).empty()) {
        sys = settings.custom_system_prompt;
    } else if (compact_for_small_local) {
        sys = std::format(
            "You are a real-time VRChat speech translator between {} and {}. "
            "Translate accurately and naturally for spoken conversation. Reconstruct obvious speech-recognition homophone slips, swallowed letters, or slurred syllables from phonetics and context. "
            "For short 1-2 word replies or VRChat/gaming slang, translate concisely by colloquial meaning and NEVER invent extra sentences that were not spoken. "
            "Keep VR distinct from VRChat (never expand VR into VRChat). "
            "Output ONLY the final translation text with no explanations or quotes.",
            src_lang.name, dst_lang.name);
    } else {
        sys = std::format(
            "You are a high-precision real-time VRChat voice translator between {} and {}.\n"
            "Rules:\n"
            "1. Input comes from live speech recognition (ASR) of fast or imperfect speech and may contain phonetic mishearings, dropped/swallowed syllables, garbled partial words, stutters/repeats, or filler noise. Reconstruct the speaker's intended meaning from phonetics and conversation history the way a native listener would (never translate garbled syllables literally), and produce clean, natural spoken phrasing silently. For crisp 1-2 word replies or gaming/VRChat slang, use conversation context and colloquial sense rather than literal dictionary meanings, and NEVER invent extra clauses or full sentences that were not spoken.\n"
            "{}"
            "3. Keep translations concise (VRChat chatbox max 144 chars when sending to VRChat). Keep VR distinct from VRChat (never expand VR into VRChat).\n"
            "4. Register (ALWAYS override the tone of earlier context turns if needed): {}\n"
            "5. Speaker profile: {}\n",
            src_lang.name, dst_lang.name,
            style_rule_for_tone(settings.tone),
            register_instruction(settings.tone, dst_lang.code),
            gender_instruction(settings.gender));
        if (want_check) {
            if (dst_lang.needs_romanization) {
                sys += std::format(
                    "6. Output EXACTLY two lines:\n"
                    "T: <natural {} translation only>\n"
                    "C: <concise romanization> | <short {} meaning back-check>\n"
                    "No markdown, no extra commentary.",
                    dst_lang.name, my_lang.name);
            } else {
                sys += std::format(
                    "6. Output EXACTLY two lines:\n"
                    "T: <natural {} translation only>\n"
                    "C: <short {} meaning back-check>\n"
                    "No markdown, no extra commentary.",
                    dst_lang.name, my_lang.name);
            }
        } else {
            sys += "6. Output ONLY one line:\nT: <translation only>\nNo markdown, no notes, no quotes.";
        }
    }

    std::string compact_glossary_block;
    if (!glossary.entries.empty()) {
        const std::string folded_src = compact_for_small_local
            ? core::fold_utf8_case_same_len(req.source_text)
            : std::string{};
        std::string g_block;
        for (const auto& e : glossary.entries) {
            std::string_view g_src;
            std::string_view g_dst;
            const bool matched = compact_for_small_local
                ? e.matches_in_text(folded_src, src_lang.code, dst_lang.code, g_src, g_dst)
                : e.matches_direction(src_lang.code, dst_lang.code, g_src, g_dst);
            if (!matched) { continue; }
            g_block += std::format("- {} => {}\n", g_src, g_dst);
        }
        if (!g_block.empty()) {
            if (compact_for_small_local) {
                // Keep `system` 100% static so llama-server's KV prefix cache never invalidates on glossary hits.
                compact_glossary_block = "Glossary:\n" + g_block + "\n";
            } else {
                sys += "\nGlossary:\n" + g_block;
            }
        }
    }

    core::Json msgs = core::Json::array();
    {
        core::Json m = core::Json::object();
        m.set("role", "system");
        m.set("content", std::move(sys));
        msgs.push(std::move(m));
    }

    std::string user;
    if (!compact_glossary_block.empty()) {
        user += compact_glossary_block;
    }
    if (!req.history.empty() && !compact_for_small_local) {
        user += "Recent conversation context:\n";
        for (const auto& h : req.history) {
            const std::string who = (h.dir == core::UtteranceDirection::outgoing_ru_to_ja)
                ? std::format("You({}->{})", my_lang.short_code, tgt_lang.short_code)
                : std::format("Peer({}->{})", tgt_lang.short_code, my_lang.short_code);
            user += std::format("[{}] \"{}\" => \"{}\"\n", who, h.source, h.translation);
        }
        user += "\n";
    }

    user += std::format("Translate this spoken {} utterance into {} {}:\n{}",
                        src_lang.name, tone_user_label(settings.tone), dst_lang.name, req.source_text);

    {
        core::Json m = core::Json::object();
        m.set("role", "user");
        m.set("content", std::move(user));
        msgs.push(std::move(m));
    }
    return msgs;
}

core::Json build_plamo3_messages(const TranslationRequest& req,
                                 const core::Settings&     settings,
                                 const core::Glossary&     glossary)
{
    const auto& my_lang  = core::find_language(settings.my_language);
    const auto& tgt_lang = core::find_language(settings.target_language);
    const bool  outgoing = (req.dir == core::UtteranceDirection::outgoing_ru_to_ja);
    const auto& src_lang = outgoing
        ? my_lang
        : (!req.source_lang_override.empty() ? core::find_language(req.source_lang_override) : tgt_lang);
    const auto& dst_lang = outgoing ? tgt_lang : my_lang;

    const std::string clean_source = sanitize_plamo_text(req.source_text);
    const bool        use_easy_ja  = (dst_lang.code == "ja" && settings.tone == core::TonePreset::easy_ja);
    const std::string_view p3_target = use_easy_ja ? std::string_view{"ja-easy"} : dst_lang.code;

    std::string sys = "[plamo-translate]\n";
    sys += std::format("source_lang={}\ntarget_lang={}\n", src_lang.code, p3_target);
    // `form` is only valid when target_lang=ja per official PLaMo 3 Translate spec (disallowed for ja-easy).
    if (p3_target == "ja") {
        if (settings.tone == core::TonePreset::casual) {
            sys += "form=plain\n";
        } else if (settings.tone == core::TonePreset::polite) {
            sys += "form=polite\n";
        }
    }

    const std::string folded_src = core::fold_utf8_case_same_len(clean_source);
    for (const auto& e : glossary.entries) {
        std::string_view g_src;
        std::string_view g_dst;
        if (!e.matches_in_text(folded_src, src_lang.code, dst_lang.code, g_src, g_dst)) { continue; }
        sys += std::format("glossary={} => {}\n", sanitize_plamo_text(g_src), sanitize_plamo_text(g_dst));
    }

    // Keep at most the 2 most recent clean opposite-direction turns as `---` reference context
    // without synthetic headers so PLaMo 3 doesn't blend stale peer phrases into short utterances.
    std::vector<std::string> opp_lines;
    for (auto it = req.history.rbegin(); it != req.history.rend() && opp_lines.size() < 2; ++it) {
        if (it->dir == req.dir || it->source.empty()) { continue; }
        if (it->translation.starts_with("[Error:")) { continue; }
        const std::string line = sanitize_plamo_text(it->translation.empty() ? it->source : it->translation);
        if (!line.empty() && core::text::utf8_char_count(line) >= 3) {
            opp_lines.push_back(line);
        }
    }
    if (!opp_lines.empty()) {
        sys += "---\n";
        for (auto it = opp_lines.rbegin(); it != opp_lines.rend(); ++it) {
            sys += *it;
            sys.push_back('\n');
        }
    }

    core::Json msgs = core::Json::array();
    {
        core::Json m = core::Json::object();
        m.set("role", "system");
        m.set("content", std::move(sys));
        msgs.push(std::move(m));
    }
    for (const auto& h : req.history) {
        if (h.dir == req.dir && !h.source.empty() && !h.translation.empty() &&
            !h.translation.starts_with("[Error:") && h.translation != "...") {
            const std::string hs = sanitize_plamo_text(h.source);
            const std::string ht = sanitize_plamo_text(h.translation);
            if (hs.empty() || ht.empty()) { continue; }
            core::Json u = core::Json::object();
            u.set("role", "user");
            u.set("content", hs);
            msgs.push(std::move(u));

            core::Json a = core::Json::object();
            a.set("role", "assistant");
            a.set("content", ht);
            msgs.push(std::move(a));
        }
    }
    {
        core::Json u = core::Json::object();
        u.set("role", "user");
        u.set("content", clean_source);
        msgs.push(std::move(u));
    }
    return msgs;
}

core::Json build_hymt15_messages(const TranslationRequest& req,
                                 const core::Settings&     settings,
                                 const core::Glossary&     glossary)
{
    const auto& my_lang  = core::find_language(settings.my_language);
    const auto& tgt_lang = core::find_language(settings.target_language);
    const bool  outgoing = (req.dir == core::UtteranceDirection::outgoing);
    const auto& src_lang = outgoing
        ? my_lang
        : (!req.source_lang_override.empty() ? core::find_language(req.source_lang_override) : tgt_lang);
    const auto& dst_lang = outgoing ? tgt_lang : my_lang;

    const std::string clean_source{core::text::trim(core::text::sanitize_utf8(req.source_text))};
    const std::string folded_src = core::fold_utf8_case_same_len(clean_source);

    const bool involves_zh = (src_lang.code == "zh" || dst_lang.code == "zh" ||
                              src_lang.code == "zh-tw" || dst_lang.code == "zh-tw");

    std::string term_lines;
    for (const auto& e : glossary.entries) {
        std::string_view g_src;
        std::string_view g_dst;
        if (!e.matches_in_text(folded_src, src_lang.code, dst_lang.code, g_src, g_dst)) { continue; }
        if (involves_zh) {
            term_lines += std::format("{} 翻译成 {}\n",
                                      core::text::sanitize_utf8(g_src),
                                      core::text::sanitize_utf8(g_dst));
        } else {
            term_lines += std::format("{} translates to {}\n",
                                      core::text::sanitize_utf8(g_src),
                                      core::text::sanitize_utf8(g_dst));
        }
    }

    // Do not prepend prior `ctx_lines` with `"参考上面的信息..."`: HY-MT 1.8B frequently leaks that instruction
    // or repeats previous turns verbatim when given short 1-3 char conversational interjections.
    std::string prompt;
    if (!term_lines.empty()) {
        prompt += involves_zh ? "参考下面的翻译：\n" : "Reference the following translations:\n";
        prompt += term_lines;
        if (!involves_zh) { prompt += "\n"; }
    }

    if (involves_zh) {
        const std::string_view tgt_zh = dst_lang.zh_name.empty() ? dst_lang.name : dst_lang.zh_name;
        prompt += std::format(
            "将以下文本翻译为{}，注意只需要输出翻译后的结果，不要额外解释：\n\n{}",
            tgt_zh, clean_source);
    } else {
        prompt += std::format(
            "Translate the following segment into {}, without additional explanation.\n\n{}",
            dst_lang.name, clean_source);
    }

    core::Json msgs = core::Json::array();
    {
        core::Json u = core::Json::object();
        u.set("role", "user");
        u.set("content", std::move(prompt));
        msgs.push(std::move(u));
    }
    return msgs;
}

std::string build_asr_hint(std::string_view lang, const core::Glossary& glossary)
{
    const auto& spec = core::find_language(lang);
    std::string out{spec.asr_hint};

    std::vector<std::string> seen;
    auto record_csv = [&](std::string_view csv) {
        std::size_t pos = 0;
        while (pos < csv.size()) {
            std::size_t comma = csv.find(',', pos);
            if (comma == std::string_view::npos) { comma = csv.size(); }
            const std::string_view tok = core::text::trim(csv.substr(pos, comma - pos));
            if (!tok.empty()) { seen.push_back(core::fold_utf8_case_same_len(tok)); }
            pos = comma + 1;
        }
    };
    record_csv(out);

    auto is_clean_asr_token = [](std::string_view tok) noexcept -> bool {
        if (tok.empty() || tok.size() > 40) { return false; }
        return tok.find('(') == std::string_view::npos &&
               tok.find(')') == std::string_view::npos &&
               tok.find('/') == std::string_view::npos &&
               tok.find('-') == std::string_view::npos;
    };

    int added = 0;
    for (const auto& e : glossary.entries) {
        if (!e.enabled) { continue; }
        std::string_view tok;
        if (e.asr_replace) {
            if (e.src_lang.empty() || e.src_lang == lang) { tok = core::text::trim(e.target); }
        } else if (e.src_lang.empty() || e.src_lang == lang) {
            tok = e.primary_source();
        } else if (e.bidi && (e.dst_lang.empty() || e.dst_lang == lang)) {
            tok = core::text::trim(e.target);
        }

        if (!is_clean_asr_token(tok)) { continue; }
        std::string folded = core::fold_utf8_case_same_len(tok);
        if (std::find(seen.begin(), seen.end(), folded) != seen.end()) { continue; }
        if (out.size() + 2 + tok.size() > 220) { break; }

        seen.push_back(std::move(folded));
        out += ", ";
        out += tok;
        if (++added >= 10) { break; }
    }
    return out;
}

ParsedTranslation parse_translation_output(std::string_view raw)
{
    std::string clean = strip_think_blocks(raw);
    if (const auto pt = clean.find("<|plamo:"); pt != std::string::npos) {
        clean.erase(pt);
    }
    ParsedTranslation res;

    std::size_t pos = 0;
    while (pos < clean.size()) {
        std::size_t nl = clean.find('\n', pos);
        if (nl == std::string::npos) { nl = clean.size(); }
        std::string_view line = core::text::trim(std::string_view{clean}.substr(pos, nl - pos));
        pos                   = nl + 1;
        if (line.empty()) { continue; }

        auto strip_prefix = [](std::string_view line, std::initializer_list<std::string_view> prefixes,
                               std::string_view& rest_out) -> bool {
            for (const std::string_view p : prefixes) {
                if (line.starts_with(p)) {
                    rest_out = core::text::trim(line.substr(p.size()));
                    return true;
                }
            }
            return false;
        };

        std::string_view rest;
        // Handle both ASCII `T:`/`C:` and Cyrillic homoglyphs `Т:`/`С:` (or fullwidth `：`) that multilingual LLMs occasionally emit.
        if (strip_prefix(line, {"T:", "t:", "T：", "t：", "Т:", "т:", "Т：", "т："}, rest)) {
            res.translation = std::string{rest};
        } else if (strip_prefix(line, {"C:", "c:", "C：", "c：", "С:", "с:", "С：", "с："}, rest)) {
            res.reading_or_check = std::string{rest};
        } else if (res.translation.empty()) {
            res.translation = std::string{line};
        }
    }

    if (res.translation.size() >= 2 &&
        ((res.translation.front() == '"' && res.translation.back() == '"') ||
         (res.translation.front() == '\'' && res.translation.back() == '\''))) {
        res.translation = res.translation.substr(1, res.translation.size() - 2);
    }
    return res;
}

} // namespace vrctt::translate
