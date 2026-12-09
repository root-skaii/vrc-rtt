#pragma once

#include "asr/whisper_engine.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vrctt::asr {

enum class SherpaAsrKind : std::uint8_t {
    unknown     = 0,
    sense_voice = 1,
    parakeet    = 2,
    moonshine   = 3,
    gigaam      = 4,
};

// Recursively locates `sherpa-onnx-c-api.dll` inside `runtime_dir` (handles nested archive folders).
[[nodiscard]] std::string find_sherpa_dll_in_dir(std::string_view runtime_dir);

// Releases the loaded `sherpa-onnx-c-api.dll` module so Windows allows deleting or updating `sherpa-runtime`.
// Caller must unload all SherpaTenVadInstance, SherpaGtcrnDenoiser, SherpaAsrEngine, and SherpaTtsEngine instances first.
void unload_sherpa_runtime_dll() noexcept;

struct SherpaTtsApi {
    const void* (*create_tts)(const void* config){};
    void (*destroy_tts)(const void* tts){};
    std::int32_t (*sample_rate)(const void* tts){};
    std::int32_t (*num_speakers)(const void* tts){};
    const void* (*generate_with_config)(const void* tts,
                                        const char* text,
                                        const void* gen_cfg,
                                        void*       callback,
                                        void*       arg){};
    void (*destroy_audio)(const void* audio){};
};

// Loads (if needed) sherpa-onnx-c-api.dll and resolves OfflineTts C API entry points.
[[nodiscard]] bool acquire_sherpa_tts_api(std::string_view dll_path, SherpaTtsApi& out, std::string* err_out = nullptr);

// Classifies a Sherpa-ONNX ASR model ID into its model architecture family.
[[nodiscard]] SherpaAsrKind classify_sherpa_asr_id(std::string_view model_id) noexcept;

// Normalizes a SenseVoice language label (e.g. "<|ja|>", "zh", "yue") to VRC-RTT ISO 639-1 code.
[[nodiscard]] std::string normalize_sherpa_lang_code(std::string_view raw_lang);

// Maps a VRC-RTT ISO language code to SenseVoice's recognizer `language` config
// ("zh", "ja", "ko", "en", "yue", or "auto" for auto-detect / unsupported codes).
[[nodiscard]] std::string_view normalize_sensevoice_lang(std::string_view iso_code) noexcept;

// Lightweight CPU-side TEN VAD instance backed by dynamically loaded `sherpa-onnx-c-api.dll`.
// Uses 16 ms frames (256 samples @ 16 kHz) with lower CPU RTF and faster speech-end detection than Silero VAD.
class SherpaTenVadInstance {
public:
    SherpaTenVadInstance() = default;
    ~SherpaTenVadInstance();
    SherpaTenVadInstance(const SherpaTenVadInstance&)            = delete;
    SherpaTenVadInstance& operator=(const SherpaTenVadInstance&) = delete;

    bool load(std::string_view sherpa_dll_path, std::string_view model_path, float threshold = 0.45f, int n_threads = 1);
    void unload();
    [[nodiscard]] bool is_loaded() const noexcept { return loaded_.load(std::memory_order_acquire); }

    void reset_state();
    // Evaluates 16 kHz mono PCM in 512-sample (32 ms) windows (internally two 256-sample TEN VAD frames)
    // and fills `probs_out` with per-window speech probabilities compatible with `VadSegmenter`.
    bool evaluate(std::span<const float> samples_16k, std::vector<float>& probs_out);

private:
    const void*       vad_{nullptr};
    std::atomic<bool> loaded_{false};
    std::mutex        mu_;
};

// Neural speech enhancer backed by GTCRN (`gtcrn_simple.onnx`) or DPDFNet (`dpdfnet_baseline.onnx`, with `attenuation_limit_db`).
// DPDFNet capped at 12 dB suppresses guitar/soundpad/room noise while keeping speech & singing formants intact.
class SherpaGtcrnDenoiser {
public:
    SherpaGtcrnDenoiser() = default;
    ~SherpaGtcrnDenoiser();
    SherpaGtcrnDenoiser(const SherpaGtcrnDenoiser&)            = delete;
    SherpaGtcrnDenoiser& operator=(const SherpaGtcrnDenoiser&) = delete;

    bool load(std::string_view sherpa_dll_path, std::string_view model_path, int n_threads = 1);
    bool load_dpdfnet(std::string_view sherpa_dll_path,
                      std::string_view model_path,
                      float            attenuation_limit_db = 12.0f,
                      int              n_threads            = 1);
    void unload();
    [[nodiscard]] bool        is_loaded() const noexcept { return loaded_.load(std::memory_order_acquire); }
    [[nodiscard]] bool        is_dpdfnet() const noexcept { return is_dpdfnet_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string loaded_model_path() const;

    // Denoises `samples_16k` in-place. Returns true if enhanced audio replaced the input buffer.
    bool denoise_inplace(std::vector<float>& samples_16k);

private:
    const void*        sd_{nullptr};
    std::string        model_path_;
    std::atomic<bool>  loaded_{false};
    std::atomic<bool>  is_dpdfnet_{false};
    mutable std::mutex mu_;
};

// Lightweight AudioSet acoustic scene summary from CED-Mini (`~0.011x` RTF CPU = ~30 ms per utterance).
struct AudioSceneTags {
    bool        ok{};
    float       speech_prob{};  // Speech / Conversation / Male/Female speech / Narration
    float       music_prob{};   // Music / Musical instrument / Guitar / Plucked string / Background music
    float       singing_prob{}; // Singing / Choir / Chant / Vocal music
    float       sfx_prob{};     // Sound effect / Siren / Horn / Explosion / Applause / Screaming
    std::string top_label;
    float       top_prob{};
};

// Fast CPU Audio Event Tagger backed by `sherpa-onnx` CED-Mini (`model.int8.onnx` + `class_labels_indices.csv`).
// Enables adaptive acoustic routing: bypasses denoiser on clean speech, engages DPDFNet 12 dB on singing/music,
// and optionally skips pure non-speech soundpad SFX bursts without cutting real singers.
class SherpaAudioTagger {
public:
    SherpaAudioTagger() = default;
    ~SherpaAudioTagger();
    SherpaAudioTagger(const SherpaAudioTagger&)            = delete;
    SherpaAudioTagger& operator=(const SherpaAudioTagger&) = delete;

    bool load(std::string_view sherpa_dll_path,
              std::string_view ced_model_path,
              std::string_view labels_csv_path,
              int              n_threads = 1);
    void unload();
    [[nodiscard]] bool        is_loaded() const noexcept { return loaded_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string loaded_model_path() const;

    [[nodiscard]] AudioSceneTags classify(std::span<const float> samples_16k, int top_k = 6);

private:
    const void*        tagger_{nullptr};
    std::string        model_path_;
    std::atomic<bool>  loaded_{false};
    mutable std::mutex mu_;
};

// Local ONNX ASR engine backed by dynamically loaded `sherpa-onnx-c-api.dll`.
// Supports SenseVoiceSmall (JA/ZH/KO/EN ultra-fast CPU), Parakeet TDT-CTC 0.6B JA, and Moonshine v2.
class SherpaAsrEngine {
public:
    SherpaAsrEngine() = default;
    ~SherpaAsrEngine();
    SherpaAsrEngine(const SherpaAsrEngine&)            = delete;
    SherpaAsrEngine& operator=(const SherpaAsrEngine&) = delete;

    [[nodiscard]] bool load_model(std::string_view sherpa_dll_path,
                                  std::string_view model_dir,
                                  std::string_view model_id,
                                  int              n_threads = 4,
                                  std::string*     err_out   = nullptr,
                                  std::string_view language  = "auto");
    void unload_model();

    [[nodiscard]] bool        is_model_loaded() const noexcept { return model_loaded_.load(std::memory_order_acquire); }
    [[nodiscard]] bool        is_loading() const noexcept { return loading_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string loaded_model_path() const;
    [[nodiscard]] std::string runtime_backend_label() const;

    [[nodiscard]] TranscribeResult transcribe(const TranscribeRequest& req);

private:
    mutable std::mutex load_mu_;
    mutable std::mutex mu_;
    std::atomic<bool>  model_loaded_{false};
    std::atomic<bool>  loading_{false};
    SherpaAsrKind      kind_{SherpaAsrKind::unknown};
    std::string        model_dir_;
    std::string        model_id_;
    std::string        loaded_lang_;
    const void*        rec_{nullptr};
};

} // namespace vrctt::asr
