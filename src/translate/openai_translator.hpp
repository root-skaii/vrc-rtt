#pragma once

#include "translate/prompt_builder.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <string_view>

namespace vrctt::translate {

struct EndpointSpec {
    std::string name;
    std::string base_url;
    std::string api_key;
    std::string model;
    int         timeout_ms{4500};
    bool        try_disable_thinking{true};
    bool        dashscope_no_think{false};
    bool        llama_no_think{false};
    bool        send_opencode_header{false};
    bool        compact_prompt{false};
    bool        plamo3_format{false};
    bool        hymt15_format{false};
    bool        qwen_mt_format{false};
};

// Builds the OpenAI-compatible JSON payload for Alibaba DashScope Qwen-MT (`qwen-mt-flash` / `plus` / `lite`).
[[nodiscard]] core::Json build_qwen_mt_payload(std::string_view          model,
                                               const TranslationRequest& req,
                                               const core::Settings&     settings,
                                               const core::Glossary&     glossary);

struct TranslationResult {
    bool        ok{};
    std::string translation;
    std::string reading_or_check;
    std::string engine_used;
    double      elapsed_ms{};
    double      ttft_ms{};      // Time to first streamed translation token (0 if non-streaming/cached)
    double      line1_ms{};     // Time when final translation line (`T:`) finished streaming (before `C:` back-check)
    std::string error;
};

// Calls an OpenAI-compatible /chat/completions endpoint with SSE token streaming.
// `on_translation_ready` (optional) fires immediately during SSE streaming once line 1 (`T:`) completes
// with a newline (when Back-Check `C:` follows), enabling OSC & TTS dispatch ~450-1200 ms earlier.
[[nodiscard]] TranslationResult run_openai_compat_translation(
    const EndpointSpec&                             ep,
    const TranslationRequest&                       req,
    const core::Settings&                           settings,
    const core::Glossary&                           glossary,
    const std::function<void(std::string_view acc)>& on_partial_text      = {},
    std::atomic<bool>*                              cancel_flag          = nullptr,
    const std::function<void(std::string_view txt)>& on_translation_ready = {});

} // namespace vrctt::translate
