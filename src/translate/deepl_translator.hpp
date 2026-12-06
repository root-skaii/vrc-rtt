#pragma once

#include "translate/openai_translator.hpp"

#include <atomic>
#include <string>
#include <string_view>

namespace vrctt::translate {

// Maps VRC-RTT ISO 639-1 codes to DeepL v2 source/target language codes (e.g. "zh" -> "ZH-HANS", "en" -> "EN-US").
[[nodiscard]] std::string map_deepl_lang_code(std::string_view iso_code, bool is_target);

// Selects api-free.deepl.com for Free keys (ending in ":fx") and api.deepl.com for Pro keys.
[[nodiscard]] std::string deepl_endpoint_url(std::string_view api_key);

// Builds the DeepL /v2/translate JSON request body (including formality mapping from TonePreset).
[[nodiscard]] core::Json build_deepl_payload(const TranslationRequest& req,
                                             const core::Settings&     settings);

// Translates via the official DeepL REST v2 API (Free or Pro).
[[nodiscard]] TranslationResult run_deepl_translation(const TranslationRequest& req,
                                                      const core::Settings&     settings,
                                                      std::string_view          api_key,
                                                      std::atomic<bool>*        cancel_flag = nullptr);

} // namespace vrctt::translate
