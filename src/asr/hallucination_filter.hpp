#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace vrctt::asr {

struct FilterDecision {
    bool        keep{};
    std::string cleaned_text;
    std::string reject_reason;
};

// Cleans Whisper output and rejects known silence hallucinations, extreme repetitions, or empty/symbol-only strings.
[[nodiscard]] FilterDecision filter_asr_output(std::string_view                raw_text,
                                               float                           avg_no_speech_prob,
                                               const std::vector<std::string>& blocklist,
                                               float                           avg_logprob = 0.0f);

} // namespace vrctt::asr
