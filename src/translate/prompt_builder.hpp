#pragma once

#include "core/glossary.hpp"
#include "core/json.hpp"
#include "core/session_store.hpp"
#include "core/settings.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace vrctt::translate {

struct ContextTurn {
    core::UtteranceDirection dir{};
    std::string              source;
    std::string              translation;
};

struct TranslationRequest {
    core::UtteranceDirection dir{core::UtteranceDirection::outgoing_ru_to_ja};
    std::string              source_text;
    std::vector<ContextTurn> history;
    std::string              source_lang_override; // optional detected ISO code (e.g. "en", "ko") for incoming auto-detect
};

struct ParsedTranslation {
    std::string translation;
    std::string reading_or_check;
};

// Builds static system prompt + glossary prefix (cache-friendly) and compact user message with recent turns.
[[nodiscard]] core::Json build_chat_messages(const TranslationRequest& req,
                                             const core::Settings&     settings,
                                             const core::Glossary&     glossary,
                                             bool                      compact_for_small_local = false);

// Builds native PLaMo 3 Translate `[plamo-translate]` system header + user/assistant translation history.
[[nodiscard]] core::Json build_plamo3_messages(const TranslationRequest& req,
                                               const core::Settings&     settings,
                                               const core::Glossary&     glossary);

// Builds native Tencent HY-MT1.5/HY-MT3 single-user-message translation prompt (ZH vs non-ZH templates, glossary).
[[nodiscard]] core::Json build_hymt15_messages(const TranslationRequest& req,
                                               const core::Settings&     settings,
                                               const core::Glossary&     glossary);

// Builds Whisper initial_prompt vocabulary hint from enabled glossary terms.
[[nodiscard]] std::string build_asr_hint(std::string_view lang, const core::Glossary& glossary);

// Parses `T: ...` / `C: ...` (or plain text fallback) cleanly and strips stray quotes/think tags.
[[nodiscard]] ParsedTranslation parse_translation_output(std::string_view raw);

} // namespace vrctt::translate
