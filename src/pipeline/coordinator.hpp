#pragma once

#include "asr/qwen_asr_engine.hpp"
#include "asr/sherpa_engine.hpp"
#include "asr/vad_segmenter.hpp"
#include "asr/whisper_engine.hpp"
#include "audio/flight_recorder.hpp"
#include "audio/noise_suppressor.hpp"
#include "audio/resampler.hpp"
#include "audio/tts_engine.hpp"
#include "audio/wasapi_capture.hpp"
#include "core/env.hpp"
#include "core/glossary.hpp"
#include "core/models.hpp"
#include "core/session_store.hpp"
#include "core/settings.hpp"
#include "core/sysinfo.hpp"
#include "osc/vrchat_osc.hpp"
#include "translate/router.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vrctt::pipeline {

struct TelemetryStats {
    std::uint64_t mic_utterances{};
    std::uint64_t peer_utterances{};
    std::uint64_t hallucinations_dropped{};
    std::uint64_t translations_ok{};
    std::uint64_t translations_failed{};
    std::uint64_t cache_hits{};
    std::size_t   cache_size{};
    double        last_asr_ms{};
    double        last_llm_ms{};
    double        last_ttft_ms{};
    double        last_total_ms{};

    std::vector<float> asr_history;
    std::vector<float> llm_history;
    std::vector<float> total_history;
};

struct OpenCodeModelsState {
    bool                     loading{};
    std::vector<std::string> models;
    std::string              status;
    std::string              error;
};

struct TtsRemoteVoicesState {
    bool                               loading{};
    int                                provider{};
    std::string                        endpoint_url;
    std::vector<audio::RemoteTtsVoice> voices;
    std::string                        error;
};

struct ProviderTestReport {
    bool                     has_result{};
    bool                     running{};
    bool                     ok{};
    core::TranslatorProvider provider{core::TranslatorProvider::opencode};
    std::string              source_text;
    std::string              translated_text;
    std::string              reading_or_check;
    std::string              engine_name;
    double                   elapsed_ms{};
    std::string              error;
};

struct PipelineSnapshot {
    float mic_rms{};
    float peer_rms{};
    bool  mic_speaking{};
    bool  peer_speaking{};
    bool  mic_running{};
    bool  peer_running{};
    bool  peer_process_loopback{};
    bool  vrchat_muted{};
    bool          whisper_loaded{};
    bool          whisper_loading{};
    bool          mic_asr_loaded{};
    bool          peer_asr_loaded{};
    bool          silero_loaded{};
    bool          ten_vad_loaded{};
    bool          gtcrn_loaded{};
    bool          dpdfnet_loaded{};
    bool          ced_tagger_loaded{};
    bool          local_llm_running{};
    bool          osc_recv_bound{};
    int           osc_active_send_port{9000};
    int           osc_active_recv_port{9001};
    std::string   osc_query_summary;
    bool                     tts_speaking{};
    bool                     tts_synthesizing{};
    std::string              tts_error;
    std::string              tts_backend_label;
    std::string              tts_status_text;
    std::string              tts_resolved_model_id;
    std::string              tts_loaded_model_id;
    bool                     tts_local_loaded{};
    bool                     tts_local_loading{};
    bool                     tts_sidecar_running{};
    bool                     tts_sidecar_starting{};
    std::string              tts_sidecar_health_url;
    std::string              tts_sidecar_status;
    bool                     tts_passthrough_active{};
    std::vector<std::string> tts_sherpa_speakers;
    bool                     vrchat_running{};
    core::LiveMemoryStats live_mem{};
    std::size_t   active_downloads{};

    std::string mic_status;
    std::string peer_status;
    std::string asr_backend_label;
    std::string mic_asr_backend;
    std::string peer_asr_backend;
    std::string live_mic_partial;
    std::string live_peer_partial;
    std::string last_error;
    std::string my_language{"ru"};
    std::string target_language{"ja"};

    std::vector<core::UtteranceRecord> items;
    TelemetryStats                     telemetry;
    audio::FlightRecorderStatus        recorder;
};

struct AsrJob {
    core::UtteranceDirection dir{};
    std::vector<float>       samples_16k;
    bool                     is_partial{};
};

enum class AsrEnqueueOutcome : std::uint8_t {
    queued,
    dropped_partial_busy,
    dropped_oldest_final,
};

// Bounded per-stream ASR job queue helper: partials preempt on arrival of a final and are capped when busy;
// finals drop the oldest stale utterance if the backlog reaches `max_finals`.
[[nodiscard]] AsrEnqueueOutcome enqueue_bounded_asr_job(std::deque<AsrJob>& queue,
                                                        AsrJob              job,
                                                        std::size_t         max_partials = 2,
                                                        std::size_t         max_finals   = 4);

// Echo Guard helper: when VRChat peer audio is actively speaking (or within cooldown) and the user is not
// clearly speaking over them (barge-in when mic_rms >= peer_rms * 1.45f), raises the effective Mic VAD
// threshold by subtracting `boost` from each window probability (clamped to >= 0.0f).
void apply_echo_guard(std::span<float> probs,
                      bool             peer_active,
                      float            mic_rms,
                      float            peer_rms,
                      float            boost) noexcept;

// Appends the trailing clean portion of recent same-stream speech (<= max_recent_chars UTF-8 chars)
// onto the static ASR language/glossary hint so Whisper can recover muffled or packet-loss words from context.
[[nodiscard]] std::string build_rolling_asr_prompt(std::string_view base_hint,
                                                   std::string_view recent_text,
                                                   std::size_t      max_recent_chars = 120);

class Coordinator {
public:
    Coordinator(core::Settings& settings, core::EnvConfig& env, core::Glossary& glossary, core::ModelManager& models);
    ~Coordinator();
    Coordinator(const Coordinator&)            = delete;
    Coordinator& operator=(const Coordinator&) = delete;

    void start(std::function<void()> wake_ui);
    void stop();

    void apply_audio_and_osc_settings();
    void sync_language_and_tts();
    void reload_asr_models(bool force_vad = false);
    void prewarm_local_llm_async();
    void reload_env(std::string* status_msg = nullptr);

    // Submits manual text from quick-compose bar (sends target-language text directly if unmistakable script, else translates).
    void submit_manual_text(std::string text, bool send_raw_if_target = true);
    void resend_to_osc(std::uint64_t item_id);
    void clear_chatbox();
    void send_osc_ping();
    void run_synthetic_test(core::UtteranceDirection dir, std::string sample_text);
    void test_provider_async(core::TranslatorProvider provider, std::string sample_text);
    [[nodiscard]] ProviderTestReport  provider_test_snapshot() const;
    void fetch_opencode_models_async();
    [[nodiscard]] OpenCodeModelsState opencode_models_snapshot() const;
    void fetch_custom_models_async();
    [[nodiscard]] OpenCodeModelsState custom_models_snapshot() const;
    void fetch_remote_tts_voices_async(bool ensure_sidecar = false, bool report_errors = false);
    [[nodiscard]] TtsRemoteVoicesState remote_tts_voices_snapshot() const;
    void test_tts(std::string sample_text, std::string lang_code);
    void stop_tts();
    void toggle_tts_passthrough();
    void stop_tts_sidecar();
    void clear_translation_cache();
    [[nodiscard]] std::string         take_voice_draft();
    void clear_history();

    // Local Audio Flight Recorder (strictly local-only research capture)
    void apply_recorder_settings();
    bool save_recorder_incident_clip(std::string tag = {});
    bool tag_last_recorder_incident(std::string tag);
    bool start_recorder_session();
    void stop_recorder_session();
    void delete_all_recordings();
    [[nodiscard]] bool take_recorder_hotkey_toast() noexcept;

    // Safely unloads model if active, then deletes it via ModelManager.
    bool delete_model_safely(std::string_view id, std::string* err_out = nullptr);
    // Unloads all Sherpa-ONNX instances and frees sherpa-onnx-c-api.dll so runtime files can be upgraded.
    void unload_sherpa_runtime();

    [[nodiscard]] PipelineSnapshot  snapshot() const;
    [[nodiscard]] core::SystemInfo  sysinfo() const;
    [[nodiscard]] std::string       export_markdown() const;
    [[nodiscard]] std::string       session_jsonl_path() const;

    // Updates PTT state via Win32 GetAsyncKeyState (works while VRChat is foreground).
    void poll_global_hotkeys();

private:
    struct AsrStreamWorker {
        std::mutex              mu;
        std::condition_variable cv;
        std::deque<AsrJob>      queue;
        std::jthread            thread;
    };

    struct TranslateJob {
        core::UtteranceDirection dir{};
        std::string              source_text;
        double                   asr_ms{};
        bool                     send_to_osc{};
        std::string              source_lang_override;
    };

    struct TranslateLane {
        std::mutex               mu;
        std::condition_variable  cv;
        std::deque<TranslateJob> queue;
        std::jthread             thread;
    };

    struct TranslateWorker {
        std::shared_ptr<std::atomic<bool>> done;
        std::jthread                       thread;
    };

    void asr_worker_loop(bool is_mic);
    void translate_lane_loop(bool outgoing_lane);
    void enqueue_translation(TranslateJob job);
    void asr_loader_loop();
    void reload_asr_models_impl(const std::string& vad_id,
                                bool               force_vad,
                                const std::string& mic_asr_id,
                                const std::string& peer_asr_id,
                                const std::string& mic_lang,
                                const std::string& peer_lang,
                                bool               peer_auto_detect,
                                bool               use_gpu,
                                int                gpu_device,
                                int                cpu_threads,
                                bool               low_priority,
                                bool               reserve_cores,
                                bool               gtcrn_enabled,
                                float              mic_vad_thresh,
                                float              peer_vad_thresh);
    void translate_and_dispatch(core::UtteranceDirection dir,
                                std::string              source_text,
                                double                   asr_ms,
                                bool                     send_to_osc,
                                std::string              source_lang_override = {});
    void spawn_translate_worker(std::function<void()> fn);
    void dispatch_raw_target_to_osc(std::string text);
    void unload_sherpa_locked();
    void configure_tts();
    void enqueue_asr(AsrJob job);
    void push_wake();
    [[nodiscard]] core::Json build_recorder_settings_snapshot() const;

    core::Settings&            settings_;
    core::EnvConfig&           env_;
    core::Glossary&            glossary_;
    core::ModelManager&        models_;
    core::SystemInfo           sys_;
    core::SessionStore         session_;

    audio::WasapiCaptureStream mic_cap_;
    audio::WasapiCaptureStream peer_cap_;

    asr::WhisperEngine                  whisper_;      // Mic Whisper engine (or shared when mic == peer)
    asr::WhisperEngine                  peer_whisper_; // Dedicated VRChat Peer Whisper/Kotoba engine when mic != peer
    asr::QwenAsrEngine                  qwen_asr_;     // Shared Qwen3-ASR llama-server engine
    asr::SherpaAsrEngine                mic_sherpa_;   // Mic Sherpa-ONNX engine (SenseVoice / Parakeet JA / Moonshine)
    asr::SherpaAsrEngine                peer_sherpa_;  // Dedicated Peer Sherpa-ONNX engine when mic != peer
    std::atomic<bool>                   mic_uses_qwen_{false};
    std::atomic<bool>                   peer_uses_qwen_{false};
    std::atomic<bool>                   mic_uses_sherpa_{false};
    std::atomic<bool>                   peer_uses_sherpa_{false};
    std::atomic<bool>                   peer_shares_mic_whisper_{true};
    std::atomic<bool>                   peer_shares_mic_sherpa_{false};
    std::unique_ptr<asr::SileroVadInstance>    mic_vad_model_;
    std::unique_ptr<asr::SileroVadInstance>    peer_vad_model_;
    std::unique_ptr<asr::SherpaTenVadInstance> mic_ten_vad_;
    std::unique_ptr<asr::SherpaTenVadInstance> peer_ten_vad_;
    asr::SherpaGtcrnDenoiser                   mic_gtcrn_;
    asr::SherpaGtcrnDenoiser                   peer_dpdfnet_;
    asr::SherpaAudioTagger                     peer_ced_tagger_;
    audio::NoiseSuppressor              mic_ns_;
    audio::NoiseSuppressor              peer_ns_;
    audio::StreamingAgc                 peer_agc_;
    std::vector<float>                  mic_ns_buf_;
    std::vector<float>                  peer_ns_buf_;
    asr::VadSegmenter                   mic_seg_;
    asr::VadSegmenter                   peer_seg_;
    mutable std::mutex                  mic_vad_mu_;
    mutable std::mutex                  peer_vad_mu_;

    translate::TranslationRouter router_;
    osc::VrchatOsc               osc_;
    audio::TtsEngine             tts_;
    audio::FlightRecorder        recorder_;

    std::atomic<bool>         stop_req_{false};
    std::atomic<bool>         vrchat_muted_{false};
    std::atomic<bool>         ptt_down_{false};
    bool                      tts_passthrough_prev_{false};
    bool                      recorder_clip_prev_{false};
    std::atomic<bool>         recorder_hotkey_saved_toast_{false};
    std::atomic<bool>         peer_speaking_atomic_{false};
    std::atomic<std::int64_t> last_peer_voice_ms_{0};
    std::atomic<float>        last_peer_rms_{0.0f};
    std::atomic<float>        last_mic_rms_{0.0f};
    std::atomic<bool>         peer_auto_detect_lang_{false};
    std::atomic<bool>         tts_echo_guard_{true};

    AsrStreamWorker mic_asr_;
    AsrStreamWorker peer_asr_;
    TranslateLane   outgoing_tx_;
    TranslateLane   incoming_tx_;
    std::atomic<std::int64_t> last_mic_rms_wake_ms_{0};
    std::atomic<std::int64_t> last_peer_rms_wake_ms_{0};
    std::atomic<bool>         prewarm_busy_{false};

    std::mutex              reload_mu_;
    std::condition_variable reload_cv_;
    bool                    reload_pending_{false};
    bool                    pending_force_vad_{false};
    std::string             pending_vad_id_;
    std::string             loaded_vad_path_;
    std::string             pending_mic_asr_id_;
    std::string             pending_peer_asr_id_;
    std::string             pending_mic_lang_;
    std::string             pending_peer_lang_;
    bool                    pending_peer_auto_detect_{false};
    bool                    pending_use_gpu_{true};
    int                     pending_gpu_device_{-1};
    int                     pending_cpu_threads_{4};
    bool                    pending_low_priority_{true};
    bool                    pending_reserve_cores_{true};
    bool                    pending_gtcrn_enabled_{false};
    float                   pending_mic_vad_thresh_{0.45f};
    float                   pending_peer_vad_thresh_{0.45f};
    std::atomic<bool>       asr_reload_busy_{false};
    std::atomic<bool>       vrchat_running_{false};
    std::atomic<std::int64_t> last_housekeeping_ms_{0};
    core::LiveMemoryStats   cached_mem_{};
    std::mutex              asr_reload_exec_mu_;
    std::jthread            asr_loader_thread_;

    mutable std::mutex                 state_mu_;
    std::function<void()>              wake_ui_;
    PipelineSnapshot                   snap_;
    ProviderTestReport                 provider_test_;
    OpenCodeModelsState                opencode_models_;
    OpenCodeModelsState                custom_models_;
    TtsRemoteVoicesState               remote_tts_voices_;
    std::string                        voice_draft_;
    std::uint64_t                      next_id_{1};
    std::vector<TranslateWorker>       translate_workers_;
    std::mutex                         workers_mu_;
};

} // namespace vrctt::pipeline
