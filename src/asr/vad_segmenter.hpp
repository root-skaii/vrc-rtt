#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace vrctt::asr {

struct VadParams {
    float threshold{0.48f};
    int   min_speech_ms{180};
    int   min_silence_ms{450};  // Patient enough for brief natural mid-sentence thinking pauses
    int   soft_split_ms{5500};  // After 5.5s of nonstop speech, split cleanly on the next brief breath
    int   soft_silence_ms{160}; // Brief breath duration used once speech passes `soft_split_ms`
    int   max_speech_ms{9500};  // Hard cap with lowest-energy valley split if speaker never breathes
    int   pre_roll_ms{350};
    int   partial_interval_ms{550};
    bool  emit_partials{true};
    bool  adaptive_endpoint{true}; // Tightens trailing silence wait (~30%) on crisp short interjections (<1.8s)
};

struct VadCallbacks {
    // Returns speech probabilities in [0, 1] for each 512-sample (32 ms) window in `samples_16k`.
    std::function<void(std::span<const float> samples_16k, std::vector<float>& probs_out)> evaluate_probs;
    std::function<void()>                       reset_vad_state;
    std::function<void()>                       on_speech_start;
    std::function<void(std::span<const float>)> on_partial_audio;
    std::function<void(std::vector<float>)>     on_utterance_complete;
};

// Streaming VAD segmenter operating on 16 kHz mono float32 audio in 512-sample (32 ms) windows.
class VadSegmenter {
public:
    static constexpr int k_sample_rate   = 16000;
    static constexpr int k_window_size   = 512; // 32 ms
    static constexpr int k_window_ms     = 32;

    void configure(const VadParams& params, VadCallbacks callbacks);
    void reset();

    void push_samples(std::span<const float> samples_16k);
    void flush();

    [[nodiscard]] bool  is_speaking() const noexcept { return in_speech_; }
    [[nodiscard]] bool  has_buffered_audio() const noexcept
    {
        return in_speech_ || !pending_.empty() || !pre_roll_.empty();
    }
    [[nodiscard]] float last_speech_prob() const noexcept { return last_prob_; }

private:
    void process_batch();
    void process_window(std::span<const float> win, float prob);
    void finalize_utterance(bool valley_split);

    VadParams          params_;
    VadCallbacks       cb_;
    std::vector<float> pending_;
    std::vector<float> pre_roll_;
    std::vector<float> utterance_;
    std::vector<float> probs_scratch_;

    bool  in_speech_{false};
    int   active_windows_{0};
    int   silence_windows_{0};
    int   since_partial_ms_{0};
    int   bad_vad_windows_{0};
    float last_prob_{0.0f};
};

} // namespace vrctt::asr
