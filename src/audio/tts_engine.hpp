#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vrctt::audio {

enum class TtsProvider : std::uint8_t {
    off             = 0,
    windows_natural = 1, // Built-in Windows OneCore / Natural & SAPI5 voices (offline, 0 ms startup)
    voicevox        = 2, // Local VOICEVOX engine (http://127.0.0.1:50021, expressive Japanese neural TTS)
    openai_compat   = 3, // OpenAI /v1/audio/speech (Kokoro-FastAPI, Piper-HTTP, OpenedAI-Speech, OpenAI)
};

enum class TtsDirectionMode : std::uint8_t {
    incoming_only = 0, // Speak translated VRChat voices into your headphones
    outgoing_only = 1, // Speak your translated outgoing text (e.g. into headphones or VB-CABLE)
    both          = 2,
};

struct TtsVoiceInfo {
    std::string id;       // Token ID (Windows) or voice/speaker identifier
    std::string name;     // Human-readable name
    std::string lang_hex; // LCID hex (e.g. "411" = JA, "419" = RU, "409" = EN) when known
    bool        is_onecore{};
};

struct TtsConfig {
    TtsProvider      provider{TtsProvider::off};
    TtsDirectionMode direction{TtsDirectionMode::incoming_only};
    std::string      voice;                                        // Empty/"auto" = match language automatically
    std::string      base_url{"http://127.0.0.1:8880/v1"};         // OpenAI-compat / Kokoro URL
    std::string      voicevox_url{"http://127.0.0.1:50021"};       // VOICEVOX URL
    std::string      model{"kokoro"};                              // OpenAI-compat TTS model
    std::string      api_key;                                      // Optional Bearer key
    std::string      output_device_name;                           // Empty = default Windows audio output
    float            volume{0.85f};                                // 0.0 .. 1.0
    float            speed{1.0f};                                  // 0.6 .. 1.6
};

struct WavPcm {
    std::uint16_t             channels{};
    std::uint32_t             sample_rate{};
    std::uint16_t             bits_per_sample{};
    std::vector<std::int16_t> samples;
};

// Pure helpers (unit-tested in vrc_rtt_selftest).
[[nodiscard]] bool        parse_wav_pcm(std::span<const std::uint8_t> wav_bytes, WavPcm& out);
[[nodiscard]] std::string build_openai_tts_payload(std::string_view model,
                                                   std::string_view voice,
                                                   std::string_view text,
                                                   float            speed);
[[nodiscard]] std::string build_voicevox_query_url(std::string_view base_url,
                                                   std::string_view text,
                                                   std::string_view speaker_id);
[[nodiscard]] std::string build_voicevox_synth_url(std::string_view base_url,
                                                   std::string_view speaker_id);

// Enumerates Windows OneCore / Natural + SAPI5 voices installed on this machine.
[[nodiscard]] std::vector<TtsVoiceInfo> enumerate_windows_tts_voices();

// Enumerates Windows waveOut playback device names (for routing TTS to headphones or VB-CABLE).
[[nodiscard]] std::vector<std::string> enumerate_tts_output_devices();

// Asynchronous queued TTS playback engine with Echo Guard activity reporting.
class TtsEngine {
public:
    TtsEngine() = default;
    ~TtsEngine();
    TtsEngine(const TtsEngine&)            = delete;
    TtsEngine& operator=(const TtsEngine&) = delete;

    void start();
    void stop();
    void configure(TtsConfig cfg);

    // Enqueues text to be spoken asynchronously (caps queue depth to avoid stale backlog).
    void speak(std::string text, std::string lang_code);
    void cancel_all();

    [[nodiscard]] bool         is_speaking() const noexcept { return speaking_.load(std::memory_order_acquire); }
    [[nodiscard]] std::int64_t last_spoken_ms() const noexcept { return last_spoken_ms_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string  last_error() const;

private:
    struct Job {
        std::string text;
        std::string lang_code;
    };

    void worker_loop();
    bool speak_windows_sapi(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool speak_voicevox(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool speak_openai_compat(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool play_wav_bytes(std::span<const std::uint8_t> wav_bytes,
                        float                         volume,
                        std::string_view              output_device_name,
                        std::string&                  err_out);

    mutable std::mutex      mu_;
    std::condition_variable cv_;
    TtsConfig               cfg_{};
    std::deque<Job>         queue_;
    std::string             last_error_;

    std::atomic<bool>         stop_req_{false};
    std::atomic<bool>         cancel_cur_{false};
    std::atomic<bool>         speaking_{false};
    std::atomic<std::int64_t> last_spoken_ms_{0};
    std::jthread              thread_;
};

} // namespace vrctt::audio
