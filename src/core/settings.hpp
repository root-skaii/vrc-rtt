#pragma once

#include "core/vr_overlay_logic.hpp"
#include "strata/config.hpp"
#include "strata/keybinds.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vrctt::core {

enum class MicCaptureMode : std::uint8_t {
    voice_activity = 0, // Silero VAD auto
    push_to_talk   = 1, // hold hotkey to talk
    push_to_mute   = 2, // hold hotkey to mute
};

enum class TonePreset : std::uint8_t {
    casual  = 0, // Natural spoken / タメ口
    polite  = 1, // Polite / です・ます
    match   = 2, // Match speaker's register
    easy_ja = 3, // Clear / Easy speech (やさしい日本語 / ja-easy when target is JA)
};

enum class SpeakerGender : std::uint8_t {
    neutral = 0,
    male    = 1,
    female  = 2,
};

enum class ChatboxFormat : std::uint8_t {
    target_only = 0, // Default: send target language only
    bilingual   = 1, // Bilingual: Target + (Source)
    ja_only     = target_only,
    ja_and_ru   = bilingual,
};

// Legacy coarse translation mode kept for settings.ini migration & compatibility.
enum class TranslatorMode : std::uint8_t {
    cloud_first = 0, // OpenCode Go DeepSeek -> Local llama-server fallback
    local_only  = 1, // Local llama-server only
    cloud_only  = 2, // Cloud OpenCode Go / OpenAI-compat only
    custom_api  = 3, // Custom OpenAI-compat -> Local fallback
};

enum class TranslatorProvider : std::uint8_t {
    opencode          = 0, // OpenCode Go
    dashscope_qwen_mt = 1, // Alibaba DashScope Qwen-MT (qwen-mt-flash / plus / lite)
    dashscope_qwen    = 2, // Alibaba DashScope Qwen Chat (qwen-flash / turbo / plus)
    google_free       = 3, // Google Translate Free (zero API key)
    local_llm         = 4, // Local llama-server GGUF
    custom_openai     = 5, // Custom OpenAI-Compatible (Cerebras, Groq, Gemini, OpenRouter, Ollama, LM Studio)
    deepl             = 6, // Official DeepL REST API v2 (Free :fx or Pro)
};

enum class FallbackProvider : std::uint8_t {
    none        = 0,
    local_llm   = 1,
    google_free = 2,
};

[[nodiscard]] const char* provider_display_name(TranslatorProvider p) noexcept;
[[nodiscard]] const char* provider_short_name(TranslatorProvider p) noexcept;
[[nodiscard]] const char* fallback_display_name(FallbackProvider f) noexcept;

struct LanguagePreset {
    std::string my_lang;
    std::string target_lang;
};

struct LanguagePairProfile {
    std::string   pair_key; // "<my_lang>:<target_lang>", e.g. "ru:ja"
    TonePreset    tone{TonePreset::casual};
    ChatboxFormat chatbox_format{ChatboxFormat::target_only};
    bool          show_back_check{true};
    std::string   mic_asr_id;
    std::string   peer_asr_id;
    std::string   tts_voice;
    int           tts_provider{-1}; // -1 = inherit global TTS provider, >=0 = per-pair override
    std::string   tts_model_id;     // Optional per-pair Sherpa TTS model override
};

[[nodiscard]] std::vector<LanguagePreset> parse_language_presets(std::string_view csv);
[[nodiscard]] std::string                 serialize_language_presets(const std::vector<LanguagePreset>& presets);

struct Settings {
    // Window & Appearance
    int           window_w{960};
    int           window_h{620};
    int           ui_scale_pct{100};
    std::uint32_t accent_rgb{0x7ea6e0u};
    bool          show_hud{false};
    bool          hud_click_through{false};
    bool          hud_auto_scroll{true};
    int           hud_font_delta{0}; // -1 = compact, 0 = normal, +1 = large
    bool          live_auto_scroll{true};
    bool          live_compact_mode{false};
    bool          voice_typing_mode{false}; // Mic ASR populates composer for review/edit before sending
    int           hud_x{40};
    int           hud_y{40};
    int           hud_w{420};
    int           hud_h{210};
    float         hud_opacity{0.86f};

    // SteamVR / OpenVR In-VR Overlay
    bool         vr_overlay_enabled{false};
    VrAnchorMode vr_overlay_anchor{VrAnchorMode::face_rigid};
    std::array<VrTransformConfig, 5> vr_transforms{
        default_vr_transform(VrAnchorMode::face_rigid),
        default_vr_transform(VrAnchorMode::face_smooth),
        default_vr_transform(VrAnchorMode::left_arm),
        default_vr_transform(VrAnchorMode::right_arm),
        default_vr_transform(VrAnchorMode::world),
    };
    float vr_overlay_opacity{0.90f};
    int   vr_overlay_font_delta{0};        // -1 compact, 0 normal, +1 large
    bool  vr_overlay_gaze_fade{true};      // Arm anchors: fade in when raised toward HMD
    float vr_overlay_gaze_min_opacity{0.08f};
    float vr_overlay_smooth_speed{6.0f};   // Smooth follow responsiveness (face_smooth)
    int   vr_overlay_auto_hide_sec{0};     // 0 = always visible; >0 fades out after N sec silence
    bool  vr_overlay_world_grab{false};    // World anchor: enable controller laser + trigger/grip grab-to-move

    [[nodiscard]] VrTransformConfig& active_vr_transform() noexcept
    {
        return vr_transforms[std::min<std::size_t>(static_cast<std::size_t>(vr_overlay_anchor), vr_transforms.size() - 1)];
    }
    [[nodiscard]] const VrTransformConfig& active_vr_transform() const noexcept
    {
        return vr_transforms[std::min<std::size_t>(static_cast<std::size_t>(vr_overlay_anchor), vr_transforms.size() - 1)];
    }

    // Audio
    std::string    mic_device_id; // empty = default communications/capture
    std::string    speaker_device_id; // empty = default render device (only used if allow_speaker_fallback is true)
    bool           mic_enabled{true};
    bool           peer_enabled{true};
    bool           prefer_vrchat_process_loopback{true};
    bool           allow_speaker_fallback{false}; // false = strictly isolate VRChat.exe audio only
    std::string    target_process_name{"VRChat.exe"};
    MicCaptureMode mic_mode{MicCaptureMode::voice_activity};
    strata::key_chord ptt_chord{strata::key::v, false, false, false};
    float          mic_gain{1.0f};
    float          peer_gain{1.2f};
    int            mic_noise_suppression{1};  // 0=Off, 1=HPF 85Hz, 2=Standard, 3=Strong
    int            peer_noise_suppression{0}; // 0=Off, 1=HPF 85Hz, 2=Standard, 3=Strong
    float          vad_threshold{0.48f};      // Mic Silero VAD threshold
    float          peer_vad_threshold{0.38f}; // VRChat Peer Silero VAD threshold (catches quieter distant avatars)
    bool           echo_guard_enabled{true};  // Temporarily raises Mic gate while VRChat audio is speaking
    float          echo_guard_boost{0.25f};   // Extra Mic VAD threshold boost during VRChat speech (barge-in overrides)
    bool           peer_auto_detect_lang{false}; // Auto-detect incoming VRChat language (skips translating my_language)
    int            vad_min_silence_ms{420};      // Mic phrase end pause (ms)
    int            peer_vad_min_silence_ms{580}; // VRChat Peer pause patience (bridges internet lag dropouts)
    int            vad_min_speech_ms{180};
    int            vad_max_speech_ms{9500};
    bool           adaptive_endpoint{false};  // Optional: ~30% shorter silence wait on <1.8s replies (may split 300ms pauses)
    bool           peer_auto_gain{true};      // Noise-floor-aware pre-VAD streaming AGC for quiet/distant VRChat avatars
    int            peer_center_focus{0};      // VRChat 3D Stereo Center-Focus: 0=Off, 1=Gentle, 2=Focused
    bool           peer_dpdfnet_enabled{false};    // Optional: DPDFNet Baseline (12 dB cap) for guitar/soundpad/noisy peer voices
    bool           peer_ced_tagger_enabled{false}; // Optional: CED-Mini smart router (clean bypass / music->DPDFNet / ♪ tag)
    bool           peer_skip_pure_sfx{false};      // Optional (with CED-Mini): skip pure non-speech soundpad/instrumental bursts
    bool           gtcrn_mic_denoiser{false}; // Optional: neural GTCRN denoiser for noisy mics (~0.09x RTF CPU)
    bool           sync_vrchat_mute{true};

    // ASR (whisper.cpp / Qwen3-ASR - Mic and VRChat can use separate specialized models)
    std::string active_whisper_id{"whisper-large-v3-turbo-q8_0"}; // Mic S2T model
    std::string active_peer_asr_id;                               // VRChat S2T model (empty = share Mic model)
    std::string active_vad_id{"silero-vad-v6"};
    bool        whisper_use_gpu{true};
    int         whisper_gpu_device{-1};     // -1 = Auto (default GPU), >= 0 = specific Vulkan GPU / iGPU index
    bool        whisper_dynamic_ctx{true};  // Trims Whisper 30s audio_ctx to utterance length (~40% faster GPU, safe with greedy beam=1)
    int         whisper_beam_size{1};       // 1 = Fast Greedy (best for Turbo), 2-3 = Beam Search (full 24/32-layer models)
    bool        asr_rolling_context{false}; // Optional: feeds recent speech into Whisper initial_prompt (may skip repeated openings)
    int         whisper_threads{4};
    bool        live_partial_preview{true};
    bool        pause_partials_in_vrchat{true}; // Pause speculative 550ms partials while VRChat.exe is running

    // Performance & VRChat Coexistence
    int         perf_profile{0};            // 0 = Balanced, 1 = VRChat Low-Lag, 2 = Max Speed
    bool        low_priority_ai{true};      // BELOW_NORMAL priority + --poll 0 so VRChat main thread never stutters
    bool        reserve_vrchat_cores{true}; // Keep AI workers off Core 0 (logical CPUs 0-1) on 6+ thread CPUs
    int         local_llm_gpu_device{-1};   // -1 = Auto, >= 0 = specific Vulkan GPU / iGPU index
    int         local_llm_threads{4};       // CPU thread cap for local llama-server / Qwen3-ASR
    int         local_llm_idle_unload_min{5}; // Auto-stop idle local LLM after N min to return VRAM (0 = Off)

    [[nodiscard]] const std::string& effective_peer_asr_id() const noexcept
    {
        return active_peer_asr_id.empty() ? active_whisper_id : active_peer_asr_id;
    }

    // Translation & Languages (ISO 639-1 codes from `core/languages.hpp`)
    std::string        my_language{"ru"};     // Spoken microphone language
    std::string        target_language{"ja"}; // Language heard in VRChat / sent to Chatbox
    std::string        language_presets{"ru:ja,ru:en,en:ja"};
    bool               per_pair_profiles{true};
    std::vector<LanguagePairProfile> pair_profiles;
    TranslatorMode     translator_mode{TranslatorMode::cloud_first};
    TranslatorProvider primary_provider{TranslatorProvider::opencode};
    FallbackProvider   fallback_provider{FallbackProvider::local_llm};
    std::string        active_local_llm_id{"hymt3-1.8b-q4"};
    bool           local_llm_gpu{true};
    int            local_llm_gpu_layers{99};
    int            local_llm_port{18791};
    int            cloud_timeout_ms{4000};
    int            context_turns{5};
    TonePreset     tone{TonePreset::casual};
    SpeakerGender  gender{SpeakerGender::neutral};
    bool           show_back_check{true}; // Show romanization / meaning back-check on outgoing translations
    bool           translation_cache_enabled{true}; // 0 ms LRU cache for repeated short phrases
    bool           use_custom_prompt{false};
    std::string    custom_system_prompt;

    // VRChat OSC
    bool          osc_enabled{true};
    bool          osc_query_enabled{true}; // Auto-discover VRChat OSC port & advertise dynamic receiver port
    std::string   osc_host{"127.0.0.1"};
    int           osc_send_port{9000};
    int           osc_recv_port{9001};
    bool          osc_typing_indicator{true};
    bool          osc_play_sfx{false};
    int           osc_auto_clear_sec{0}; // 0 = disabled; >0 clears VRChat chatbox after N seconds of silence
    ChatboxFormat chatbox_format{ChatboxFormat::target_only};

    // Optional TTS Readback
    int         tts_provider{0};  // 0=Off, 1=Windows Voice, 2=VOICEVOX, 3=Kokoro/OpenAI TTS, 4=Local Sherpa TTS
    int         tts_direction{0}; // 0=Incoming (VRChat->Me), 1=Outgoing (Me->VRChat), 2=Both
    int         tts_setup_mode{1}; // Legacy field retained for INI compatibility (unified TTS UI)
    std::string tts_voice;        // Empty = auto match language / speaker 0
    std::string tts_openai_url{"http://127.0.0.1:8880/v1"};
    std::string tts_openai_model{"kokoro"};
    std::string tts_voicevox_url{"http://127.0.0.1:50021"};
    std::string tts_output_device; // Empty = System Default Audio Output
    float       tts_volume{0.85f};
    float       tts_speed{1.0f};
    // VOICEVOX / AivisSpeech expression & naturalness tuning
    float       tts_voicevox_intonation{1.18f};     // 0.50 .. 1.60 (1.0 = flat engine default; ~1.18 = more expressive)
    float       tts_voicevox_pitch{0.0f};           // -0.10 .. +0.10 (keep near 0 to avoid vocoder distortion)
    float       tts_voicevox_pause_scale{1.10f};    // 0.50 .. 1.80 (natural breathing pause at punctuation)
    float       tts_voicevox_tempo_dynamics{1.10f}; // 0.50 .. 1.80 (AivisSpeech Style-Bert-VITS2 cadence variation)
    bool        tts_voicevox_upspeak{true};         // Raise pitch naturally on questions (enable_interrogative_upspeak)
    std::string tts_sherpa_model_id; // Empty = auto resolve installed Sherpa TTS model for language
    int         tts_sherpa_threads{4};
    int         tts_sherpa_steps{5};
    float       tts_sherpa_silence_scale{0.2f};
    std::string tts_ref_audio_path; // Optional WAV reference for cloning models
    std::string tts_ref_text;
    bool        tts_wait_for_peer_silence{true};
    bool        tts_mic_passthrough{false};
    bool        tts_passthrough_hotkey_enabled{false};
    strata::key_chord tts_passthrough_chord{strata::key::f9, false, false, false};
    bool        tts_sidecar_enabled{false};
    std::string tts_sidecar_exe;
    std::string tts_sidecar_args;
    std::string tts_sidecar_health_url;
    int         tts_sidecar_idle_unload_min{5};

    // Logging & Privacy
    bool file_log_enabled{true};
    bool save_session_jsonl{true};

    // Local Audio Flight Recorder (strictly local-only, off by default)
    bool              recorder_ring_enabled{false};
    int               recorder_ring_seconds{45};   // 15..90 s rolling raw float32 RAM buffer
    bool              recorder_include_mic{false}; // Peer ON by default when active; Mic opt-in
    bool              recorder_clip_hotkey_enabled{true};
    strata::key_chord recorder_clip_chord{strata::key::f10, true, true, false}; // Ctrl+Shift+F10
    int               recorder_session_quality{0}; // 0 = 16 kHz Mono PCM16, 1 = 48 kHz Stereo PCM16
    int               recorder_max_disk_mb{2048};  // Auto-prune oldest continuous sessions above cap

    Settings() noexcept : accent_rgb{0x6d8cffu} {}

    void apply_performance_profile(int profile, unsigned logical_cpus);
    void save_current_pair_profile();
    bool apply_pair_profile(std::string_view my_lang, std::string_view target_lang);
    void scrub_deleted_asr_model(std::string_view deleted_id);
    void scrub_deleted_tts_model(std::string_view deleted_id);

    bool load(std::string_view path);
    bool save(std::string_view path) const;
};

} // namespace vrctt::core
