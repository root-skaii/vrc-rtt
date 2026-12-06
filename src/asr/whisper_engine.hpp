#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vrctt::asr {

struct TranscribeRequest {
    std::span<const float> samples_16k;
    std::string_view       language;          // ISO 639-1 code ("ru", "ja", "en", ...)
    std::string_view       initial_prompt;    // optional glossary / VRChat domain hint
    int                    threads{4};
    bool                   is_partial{false};
    bool                   dynamic_audio_ctx{true}; // Trims 30s Whisper encoder window to utterance bucket (3-6x faster)
    int                    beam_size{1};            // 1 = Greedy, 2..3 = Beam Search (final utterances only)
};

// Computes a cache-friendly bucketed `audio_ctx` size (256/384/512/768/1024/0) for `samples_16k`
// so short 1-5s utterances don't pay full 30s quadratic self-attention cost.
[[nodiscard]] int compute_dynamic_audio_ctx(std::size_t samples_16k, int max_ctx = 1500) noexcept;

struct TranscribeResult {
    bool        ok{};
    bool        aborted{};
    std::string text;
    std::string detected_language; // ISO 639-1 code when auto-detected or known (e.g. "ja", "en", "ru")
    float       avg_no_speech_prob{};
    float       avg_logprob{};
    double      elapsed_ms{};
    std::string error;
};

// Lightweight CPU-side Silero VAD instance backed by whisper.dll (`ggml-silero`).
class SileroVadInstance {
public:
    SileroVadInstance() = default;
    ~SileroVadInstance();
    SileroVadInstance(const SileroVadInstance&)            = delete;
    SileroVadInstance& operator=(const SileroVadInstance&) = delete;

    bool load(std::string_view model_path, int n_threads = 1);
    void unload();
    [[nodiscard]] bool is_loaded() const noexcept { return loaded_.load(std::memory_order_acquire); }

    void reset_state();
    // Evaluates 16kHz mono PCM in 512-sample windows and appends speech probabilities to `probs_out`.
    bool evaluate(std::span<const float> samples_16k, std::vector<float>& probs_out);

private:
    void*             vctx_{nullptr};
    std::atomic<bool> loaded_{false};
    std::mutex        mu_;
};

// Shared whisper.cpp ASR runtime (dynamically loads whisper.dll + ggml backends).
// Keeps one model in memory/VRAM and maintains independent states for Mic and Peer streams.
class WhisperEngine {
public:
    WhisperEngine() = default;
    ~WhisperEngine();
    WhisperEngine(const WhisperEngine&)            = delete;
    WhisperEngine& operator=(const WhisperEngine&) = delete;

    [[nodiscard]] bool ensure_dll_loaded(std::string* err_out = nullptr);
    [[nodiscard]] bool load_model(std::string_view model_path,
                                  bool             use_gpu,
                                  std::string*     err_out    = nullptr,
                                  std::string_view warm_lang  = "en",
                                  int              gpu_device = -1);
    void unload_model();

    [[nodiscard]] bool is_dll_loaded() const noexcept;
    [[nodiscard]] bool is_model_loaded() const noexcept;
    [[nodiscard]] bool is_loading() const noexcept { return loading_.load(std::memory_order_acquire); }
    [[nodiscard]] bool using_gpu() const noexcept { return active_gpu_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string loaded_model_path() const;
    [[nodiscard]] std::string runtime_backend_label() const;

    // Signals any running speculative partial decode to abort immediately when a finalized utterance arrives.
    void abort_partial() noexcept { abort_partial_.store(true, std::memory_order_release); }
    void clear_abort_partial() noexcept { abort_partial_.store(false, std::memory_order_release); }

    // Reloads the currently active model on CPU SIMD if Vulkan GPU runtime decoding repeatedly fails.
    [[nodiscard]] bool fallback_to_cpu_if_gpu(std::string* err_out = nullptr, std::string_view warm_lang = "en");

    [[nodiscard]] TranscribeResult transcribe(int stream_slot, const TranscribeRequest& req);

    // Creates an independent Silero VAD instance sharing the loaded whisper.dll.
    [[nodiscard]] std::unique_ptr<SileroVadInstance> create_vad();

private:
    struct Impl;
    mutable std::mutex       load_mu_;
    mutable std::mutex       mu_;
    std::atomic<bool>        abort_partial_{false};
    std::atomic<bool>        model_loaded_{false};
    std::atomic<bool>        is_parakeet_{false};
    std::atomic<bool>        active_gpu_{false};
    std::atomic<int>         active_gpu_device_{-1};
    std::atomic<bool>        loading_{false};
    std::string              model_path_;
    void*                    ctx_{nullptr};
    void*                    state_{nullptr};
};

} // namespace vrctt::asr
