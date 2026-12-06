#pragma once

#include "translate/openai_translator.hpp"

#include <atomic>
#include <string>
#include <string_view>

namespace vrctt::translate {

// RFC 3986 UTF-8 percent-encoding for query parameters.
[[nodiscard]] std::string url_encode_utf8(std::string_view input);

// Parses Google Translate `translate_a/single?client=gtx` JSON payload into concatenated translated text.
[[nodiscard]] std::string parse_google_translate_response(std::string_view json_body);

// Translates via the free public Google Translate endpoint (zero API key, low latency).
[[nodiscard]] TranslationResult run_google_free_translation(const TranslationRequest& req,
                                                            const core::Settings&     settings,
                                                            std::atomic<bool>*        cancel_flag = nullptr);

} // namespace vrctt::translate
