#pragma once

#include "audio/sherpa_tts_engine.hpp"
#include "audio/tts_server_mgr.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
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
    openai_compat   = 3, // OpenAI /v1/audio/speech (Kokoro-FastAPI, Qwen3-TTS, Irodori-TTS-Server, OpenAI)
    sherpa_local    = 4, // In-process Sherpa-ONNX CPU neural TTS (Supertonic 3, Kokoro, Piper, Pocket, ZipVoice)
};

enum class TtsDirectionMode : std::uint8_t {
    incoming_only = 0, // Speak translated incoming peer voices
    outgoing_only = 1, // Speak translated outgoing text (e.g., to headphones or a Virtual Audio Cable)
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

    // VOICEVOX / AivisSpeech expression & naturalness tuning
    float            voicevox_intonation{1.18f};                   // 0.5 .. 1.6
    float            voicevox_pitch{0.0f};                         // -0.15 .. +0.15
    float            voicevox_pause_scale{1.10f};                  // 0.5 .. 2.0
    float            voicevox_tempo_dynamics{1.10f};               // 0.5 .. 2.0 (AivisSpeech only if field exists)
    bool             voicevox_upspeak{true};                       // enable_interrogative_upspeak on /synthesis

    // In-process Sherpa-ONNX local TTS settings
    std::string sherpa_dll_path;
    std::string sherpa_model_dir;
    std::string sherpa_model_id;
    int         sherpa_threads{4};
    int         sherpa_flow_steps{5};
    float       sherpa_silence_scale{0.2f};
    std::string ref_audio_path;
    std::string ref_text;

    // Thread scheduling & VRChat coexistence
    bool low_priority{true};
    bool reserve_vrchat_cores{true};

    // Turn-taking & external sidecar options
    bool                   wait_for_peer_silence{true};
    bool                   sidecar_enabled{false};
    TtsServerLaunchOptions sidecar_opts{};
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
[[nodiscard]] std::string build_gptsovits_tts_payload(std::string_view text,
                                                      std::string_view text_lang,
                                                      std::string_view ref_audio_path,
                                                      std::string_view prompt_text,
                                                      float            speed);
[[nodiscard]] std::string build_fish_speech_tts_payload(std::string_view text,
                                                        std::string_view reference_id);
[[nodiscard]] std::string build_voicevox_query_url(std::string_view base_url,
                                                   std::string_view text,
                                                   std::string_view speaker_id);
[[nodiscard]] std::string build_voicevox_synth_url(std::string_view base_url,
                                                   std::string_view speaker_id);
[[nodiscard]] std::string build_voicevox_synth_url(std::string_view base_url,
                                                   std::string_view speaker_id,
                                                   bool             enable_interrogative_upspeak);
[[nodiscard]] std::string sanitize_voicevox_text(std::string_view text);
[[nodiscard]] std::string apply_voicevox_query_tuning(std::string_view query_json,
                                                      const TtsConfig& cfg);

// Enumerates Windows OneCore / Natural + SAPI5 voices installed on this machine.
[[nodiscard]] std::vector<TtsVoiceInfo> enumerate_windows_tts_voices();

// Selects the best matching Windows voice token ID for an explicit voice preference or ISO 639-1 language code.
[[nodiscard]] std::string select_windows_tts_voice(std::span<const TtsVoiceInfo> voices,
                                                   std::string_view              preferred_voice,
                                                   std::string_view              lang_code);

// Returns true if at least one enumerated Windows voice supports the given language code.
[[nodiscard]] bool windows_tts_has_language(std::span<const TtsVoiceInfo> voices, std::string_view lang_code);

// Enumerates Windows waveOut playback device names (for routing TTS to headphones or virtual cables).
[[nodiscard]] std::vector<std::string> enumerate_tts_output_devices();

// Detects the best Virtual Audio Cable playback device from an enumerated waveOut device list (empty if none).
[[nodiscard]] std::string detect_virtual_audio_cable(std::span<const std::string> output_devices);

// Parses a leading integer speaker ID from strings like "3" or "3: zf_1 (ZH Female)".
[[nodiscard]] int parse_speaker_id_or_default(std::string_view voice_str, int default_sid = 0) noexcept;

struct RemoteTtsVoice {
    std::string id;
    std::string label;
};

// Parses VOICEVOX / AivisSpeech GET `/speakers` JSON into `{id, "Speaker - Style"}` entries.
[[nodiscard]] std::vector<RemoteTtsVoice> parse_voicevox_speakers_json(std::string_view json_body);

// Parses OpenAI / Kokoro-FastAPI GET `/audio/voices` JSON (`{"voices":[...]}` or `[...]`).
[[nodiscard]] std::vector<RemoteTtsVoice> parse_openai_voices_json(std::string_view json_body);

// Asynchronous queued TTS playback engine with Echo Guard activity reporting.
class TtsEngine {
public:
    TtsEngine() = default;
    ~TtsEngine();
    TtsEngine(const TtsEngine&)            = delete;
    TtsEngine& operator=(const TtsEngine&) = delete;

    void set_on_update(std::function<void()> cb);
    void set_peer_busy_callback(std::function<bool()> cb);
    void start();
    void stop();
    void configure(TtsConfig cfg);

    // Enqueues text to be spoken asynchronously (caps queue depth to avoid stale backlog).
    void speak(std::string text, std::string lang_code, bool is_outgoing = false);
    void cancel_all();
    void unload_local_model();
    bool ensure_sidecar_running(std::string* err_out = nullptr);
    void stop_sidecar();
    void stop_sidecar_if_matching(std::string_view expected_health_url);
    bool unload_sidecar_if_idle(int idle_minutes);

    [[nodiscard]] bool                     is_speaking() const noexcept { return speaking_.load(std::memory_order_acquire); }
    [[nodiscard]] bool                     is_synthesizing() const noexcept { return synthesizing_.load(std::memory_order_acquire); }
    [[nodiscard]] std::int64_t             last_spoken_ms() const noexcept { return last_spoken_ms_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string              last_error() const;
    [[nodiscard]] bool                     is_local_model_loaded() const noexcept { return sherpa_tts_.is_loaded(); }
    [[nodiscard]] bool                     is_local_model_loading() const noexcept { return sherpa_tts_.is_loading(); }
    [[nodiscard]] std::string              sherpa_loaded_model_id() const { return sherpa_tts_.loaded_model_id(); }
    [[nodiscard]] bool                     is_sidecar_running() const noexcept { return sidecar_mgr_.is_running(); }
    [[nodiscard]] bool                     is_sidecar_starting() const noexcept { return sidecar_mgr_.is_starting(); }
    [[nodiscard]] std::string              active_sidecar_health_url() const { return sidecar_mgr_.active_health_url(); }
    [[nodiscard]] std::string              sidecar_status_text() const { return sidecar_mgr_.status_text(); }
    [[nodiscard]] std::vector<std::string> sherpa_voice_labels() const { return sherpa_tts_.voice_labels(); }

private:
    struct Job {
        std::string text;
        std::string lang_code;
        bool        is_outgoing{};
    };

    struct PlayChunk {
        std::vector<std::int16_t> samples;
        std::uint16_t             channels{1};
        std::uint32_t             sample_rate{24000};
        float                     volume{0.85f};
        std::string               output_device_name;
    };

    void worker_loop();
    void playback_loop();
    void enqueue_playback_chunk(PlayChunk chunk);
    bool speak_windows_sapi(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool speak_voicevox(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool speak_openai_compat(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool speak_sherpa_local(const TtsConfig& cfg, const Job& job, std::string& err_out);
    bool play_wav_bytes(std::span<const std::uint8_t> wav_bytes,
                        float                         volume,
                        std::string_view              output_device_name,
                        std::string&                  err_out);
    bool play_pcm_samples(std::vector<std::int16_t> samples,
                          std::uint16_t             channels,
                          std::uint32_t             sample_rate,
                          float                     volume,
                          std::string_view          output_device_name,
                          std::string&              err_out);

    mutable std::mutex      mu_;
    mutable std::mutex      local_mu_;
    std::condition_variable cv_;
    TtsConfig               cfg_{};
    bool                    preload_req_{false};
    std::deque<Job>         queue_;
    std::string             last_error_;
    std::function<void()>   on_update_;
    std::function<bool()>   is_peer_busy_;
    SherpaTtsEngine         sherpa_tts_;
    TtsServerManager        sidecar_mgr_;

    mutable std::mutex      play_mu_;
    std::condition_variable play_cv_;
    std::deque<PlayChunk>   play_queue_;
    void*                   play_wake_event_{nullptr}; // Win32 HANDLE signaled on cancel/stop

    std::atomic<bool>         stop_req_{false};
    std::atomic<bool>         cancel_cur_{false};
    std::atomic<bool>         speaking_{false};
    std::atomic<bool>         synthesizing_{false};
    std::atomic<std::int64_t> last_spoken_ms_{0};
    std::jthread              thread_;
    std::jthread              play_thread_;
};

} // namespace vrctt::audio
