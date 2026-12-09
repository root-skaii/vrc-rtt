#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace vrctt::audio {

enum class SherpaTtsFamily : std::uint8_t {
    unknown    = 0,
    supertonic = 1,
    kokoro     = 2,
    vits       = 3,
    matcha     = 4,
    pocket     = 5,
    zipvoice   = 6,
};

struct SherpaSynthStats {
    double ttfa_ms{};
    double total_ms{};
    double audio_s{};
    int    chunks{};
};

[[nodiscard]] SherpaTtsFamily  classify_sherpa_tts_id(std::string_view model_id) noexcept;
[[nodiscard]] std::string_view normalize_supertonic_lang(std::string_view iso_code) noexcept;
[[nodiscard]] std::vector<std::string> build_sherpa_tts_voice_labels(SherpaTtsFamily family, int num_speakers);
// Resolves English OOV words (e.g. "VRChat", "DeepSeek", "OpenAI", "RTX4090") against a model's
// English lexicon so Sherpa-ONNX v2+ Kokoro/VITS never silently skips them.
[[nodiscard]] std::string resolve_lexicon_oov_text(std::string_view                        text,
                                                   const std::unordered_set<std::string>&  known_en_words);

// In-process neural TTS engine powered by dynamically loaded `sherpa-onnx-c-api.dll`.
class SherpaTtsEngine {
public:
    SherpaTtsEngine() = default;
    ~SherpaTtsEngine();
    SherpaTtsEngine(const SherpaTtsEngine&)            = delete;
    SherpaTtsEngine& operator=(const SherpaTtsEngine&) = delete;

    [[nodiscard]] bool load_model(std::string_view sherpa_dll_path,
                                  std::string_view model_dir,
                                  std::string_view model_id,
                                  int              n_threads     = 4,
                                  float            silence_scale = 0.2f,
                                  std::string*     err_out       = nullptr);
    void unload_model();

    [[nodiscard]] bool            is_loaded() const noexcept { return loaded_.load(std::memory_order_acquire); }
    [[nodiscard]] bool            is_loading() const noexcept { return loading_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string     loaded_model_id() const;
    [[nodiscard]] std::string     loaded_model_dir() const;
    [[nodiscard]] int             num_speakers() const noexcept { return num_speakers_.load(std::memory_order_acquire); }
    [[nodiscard]] int             sample_rate() const noexcept { return sample_rate_.load(std::memory_order_acquire); }
    [[nodiscard]] SherpaTtsFamily family() const noexcept { return family_.load(std::memory_order_acquire); }
    [[nodiscard]] std::vector<std::string> voice_labels() const;

    [[nodiscard]] bool synthesize(std::string_view            text,
                                  std::string_view            lang_code,
                                  int                         speaker_id,
                                  float                       speed,
                                  float                       silence_scale,
                                  int                         flow_steps,
                                  std::string_view            ref_wav_path,
                                  std::string_view            ref_text,
                                  std::vector<std::int16_t>&  pcm_out,
                                  int&                        sr_out,
                                  std::string&                err_out,
                                  SherpaSynthStats*           stats_out = nullptr);

    // Sentence-streaming synthesis: invokes `on_chunk` as each sentence finishes synthesizing
    // so playback can start immediately while subsequent sentences synthesize in parallel.
    // Returns false on error or cancellation.
    [[nodiscard]] bool synthesize_streaming(
        std::string_view                                                     text,
        std::string_view                                                     lang_code,
        int                                                                  speaker_id,
        float                                                                speed,
        float                                                                silence_scale,
        int                                                                  flow_steps,
        std::string_view                                                     ref_wav_path,
        std::string_view                                                     ref_text,
        const std::function<bool(std::vector<std::int16_t> pcm, int sr)>&    on_chunk,
        const std::atomic<bool>*                                             cancel_flag,
        std::string&                                                         err_out,
        SherpaSynthStats*                                                    stats_out = nullptr);

private:
    mutable std::mutex             load_mu_;
    mutable std::mutex             mu_;
    mutable std::mutex             meta_mu_;
    std::atomic<bool>              loaded_{false};
    std::atomic<bool>              loading_{false};
    std::atomic<int>               num_speakers_{0};
    std::atomic<int>               sample_rate_{0};
    std::atomic<SherpaTtsFamily>   family_{SherpaTtsFamily::unknown};
    std::string                    model_id_;
    std::string                    model_dir_;
    int                            loaded_threads_{4};
    float                          loaded_silence_scale_{0.2f};
    std::unordered_set<std::string> known_en_words_;
    const void*                    tts_{nullptr};
};

} // namespace vrctt::audio
