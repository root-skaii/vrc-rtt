#pragma once

#include "audio/resampler.hpp"
#include "core/json.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vrctt::audio {

enum class RecorderSessionQuality : std::uint8_t {
    compact_16k_mono = 0, // 16 kHz mono PCM16 (~1.9 MB/min) - ideal for long VAD/ASR/music false-trigger runs
    hires_48k_stereo = 1, // Native rate stereo PCM16 (~11.5 MB/min) - for 48 kHz DPDFNet/UVR/spatial research
};

struct FlightRecorderConfig {
    std::string            root_dir;
    bool                   ring_enabled{false};
    int                    ring_seconds{45}; // 15..90 s rolling raw float32 RAM buffer
    bool                   include_mic{false};
    RecorderSessionQuality session_quality{RecorderSessionQuality::compact_16k_mono};
    int                    max_disk_mb{2048};     // Soft cap for auto-pruning oldest continuous sessions (never incidents)
    int                    session_chunk_sec{600}; // Rotate session WAV chunks every 10 minutes
};

struct VadFrameTelemetry {
    std::int64_t wall_ms{};
    bool         is_mic{};
    float        rms{};
    float        vad_prob{};
    bool         in_speech{};
    float        stereo_corr{1.0f}; // +1.0 = mono/correlated point source, ~0.0 = wide decorrelated stereo
};

struct PipelineEventRecord {
    std::int64_t wall_ms{};
    std::string  kind;       // "vad_start", "vad_end", "asr_final", "asr_filtered", "translation"
    std::string  stream;     // "peer" or "mic"
    std::string  text;       // Source / raw ASR text
    std::string  translated; // Translated output (if applicable)
    std::string  detail;     // Model/engine/filter reject reason/language
    double       elapsed_ms{};
};

struct FlightRecorderStatus {
    bool         ring_enabled{};
    bool         session_active{};
    bool         include_mic{};
    float        peer_ring_sec{};
    float        mic_ring_sec{};
    int          peer_sample_rate{};
    int          peer_channels{};
    int          mic_sample_rate{};
    int          mic_channels{};
    double       session_elapsed_sec{};
    std::uint64_t incidents_count{};
    std::uint64_t sessions_count{};
    double       disk_used_mb{};
    std::string  active_session_dir;
    std::string  last_clip_dir;
    std::string  last_clip_tag;
    std::int64_t last_clip_wall_ms{};
    std::string  last_error;
};

// Computes normalized Pearson correlation between L and R channels of interleaved stereo audio.
// Returns 1.0f for mono, silent, or identical L/R signals; lower values (~0.0..0.5) indicate wide stereo content (e.g. world BGM).
[[nodiscard]] float compute_stereo_correlation(std::span<const float> interleaved, int channels) noexcept;

// Writes an IEEE Float32 WAV (format tag 3 + fact chunk) to `utf8_path`. Preserves full dynamic range down to -120 dBFS.
[[nodiscard]] bool write_wav_float32(std::string_view       utf8_path,
                                     std::span<const float> interleaved,
                                     int                    sample_rate,
                                     int                    channels);

// Writes a standard 16-bit signed PCM WAV (format tag 1) to `utf8_path`.
[[nodiscard]] bool write_wav_pcm16(std::string_view       utf8_path,
                                   std::span<const float> interleaved,
                                   int                    sample_rate,
                                   int                    channels);

// Local-only dual-mode Audio Flight Recorder:
// - Mode A: Rolling RAM ring buffer of raw pre-DSP float32 audio + 1-action Incident Clip export with JSON telemetry.
// - Mode B: Opt-in continuous session WAV capture (chunk-rotated PCM16) + synced events.jsonl timeline.
// Strict privacy: never touches the network, never records muted microphone audio, and stores strictly under `root_dir`.
class FlightRecorder {
public:
    FlightRecorder();
    ~FlightRecorder();
    FlightRecorder(const FlightRecorder&)            = delete;
    FlightRecorder& operator=(const FlightRecorder&) = delete;

    void set_on_update(std::function<void()> cb);

    void configure(const FlightRecorderConfig& cfg);
    void stop();

    // Fast lock-light ingestion from WASAPI capture threads (no disk I/O on caller thread).
    void push_raw_peer(std::span<const float> interleaved, int sample_rate, int channels);
    void push_raw_mic(std::span<const float> interleaved, int sample_rate, int channels, bool muted);

    // Lightweight telemetry ingestion from VAD / ASR / Translator threads.
    void record_vad_frame(bool is_mic, float rms, float vad_prob, bool in_speech);
    void record_event(PipelineEventRecord ev);

    // Mode A: Snapshot the rolling ring buffer + telemetry asynchronously into `<root_dir>/incidents/<timestamp>/`.
    // Returns false if ring capture is disabled or no audio has been buffered yet.
    bool save_incident_clip(std::string tag, core::Json settings_snapshot);

    // Updates the `tag` field inside the most recently saved incident's `snapshot.json` asynchronously.
    bool tag_last_incident(std::string tag);

    // Mode B: Start/stop continuous chunked session recording into `<root_dir>/sessions/<timestamp>/`.
    bool start_session(core::Json settings_snapshot);
    void stop_session();

    // Background disk statistics refresh & privacy purge.
    void refresh_disk_stats_async();
    void delete_all_recordings_async();

    // Synchronous test helper: waits until all currently queued background writer jobs finish.
    void wait_idle_for_tests();

    [[nodiscard]] bool active_peer_tap() const noexcept
    {
        return peer_tap_active_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool active_mic_tap() const noexcept
    {
        return mic_tap_active_.load(std::memory_order_acquire);
    }

    [[nodiscard]] FlightRecorderStatus status() const;

private:
    struct RingChannel {
        int                sample_rate{0};
        int                channels{0};
        std::size_t        cap_frames{0};
        std::size_t        write_frame{0};
        std::size_t        filled_frames{0};
        std::uint64_t      total_frames{0};
        std::int64_t       last_wall_ms{0};
        std::vector<float> data;

        void reset_for_format(int sr, int ch, int seconds);
        void clear_storage();
        void push(std::span<const float> interleaved, int sr, int ch, int seconds, std::int64_t wall_ms);
        void push_silence(std::size_t frames, int sr, int ch, int seconds, std::int64_t wall_ms);
        void extract_linear(std::vector<float>& out) const;
    };

    struct IncidentWriteJob {
        std::string                      root_dir;
        std::string                      tag;
        std::int64_t                     clip_wall_ms{};
        int                              peer_sr{};
        int                              peer_ch{};
        std::vector<float>               peer_samples;
        int                              mic_sr{};
        int                              mic_ch{};
        std::vector<float>               mic_samples;
        std::vector<VadFrameTelemetry>   vad_frames;
        std::vector<PipelineEventRecord> events;
        core::Json                       settings_snapshot;
    };

    struct SessionAudioChunk {
        bool               is_mic{};
        int                sample_rate{};
        int                channels{};
        std::vector<float> interleaved;
    };

    struct SessionWavWriter {
        std::ofstream file;
        std::string   path;
        int           sample_rate{};
        int           channels{};
        int           part_index{0};
        std::uint64_t frames_in_part{0};
        std::uint64_t total_frames{0};
        std::uint64_t frames_since_flush{0};
        SincResampler resampler;
        bool          resampler_ready{};
        std::vector<float>        mono_scratch;
        std::vector<float>        resampled_scratch;
        std::vector<std::int16_t> pcm_scratch;

        bool open_next_part(std::string_view dir, std::string_view prefix, int sr, int ch);
        void write_pcm16_frames(std::span<const float> samples, int src_sr, int src_ch, RecorderSessionQuality quality,
                                std::string_view dir, std::string_view prefix, int max_chunk_sec);
        void patch_header();
        void close();
    };

    struct WriterCommand {
        enum class Kind : std::uint8_t {
            save_incident,
            tag_incident,
            start_session,
            stop_session,
            session_audio,
            session_event,
            refresh_stats,
            delete_all,
        };
        Kind                kind{Kind::refresh_stats};
        IncidentWriteJob    incident;
        std::string         tag;
        std::string         target_dir;
        core::Json          meta;
        SessionAudioChunk   audio;
        PipelineEventRecord event;
        int                 max_disk_mb{2048};
        int                 chunk_sec{600};
        RecorderSessionQuality quality{RecorderSessionQuality::compact_16k_mono};
    };

    void worker_loop();
    void handle_save_incident(const IncidentWriteJob& job);
    void handle_tag_incident(std::string_view clip_dir, std::string_view tag);
    void handle_start_session(const WriterCommand& cmd);
    void handle_stop_session();
    void handle_session_audio(const WriterCommand& cmd);
    void handle_session_event(const PipelineEventRecord& ev);
    void enforce_disk_quota(std::string_view root_dir, int max_disk_mb);
    void scan_disk_stats(std::string_view root_dir);
    void notify_ui();
    void sync_tap_atomics_locked() noexcept;

    mutable std::mutex   mu_;
    FlightRecorderConfig cfg_{};
    RingChannel          peer_ring_;
    RingChannel          mic_ring_;
    std::deque<VadFrameTelemetry>   vad_ring_;
    std::deque<PipelineEventRecord> event_ring_;
    std::atomic<float>              last_peer_stereo_corr_{1.0f};

    std::atomic<bool> peer_tap_active_{false};
    std::atomic<bool> mic_tap_active_{false};
    bool              session_requested_{false};
    std::int64_t      session_start_wall_ms_{0};

    // Cached status fields updated by worker thread
    mutable std::mutex status_mu_;
    std::uint64_t      incidents_count_{0};
    std::uint64_t      sessions_count_{0};
    double             disk_used_mb_{0.0};
    std::string        active_session_dir_;
    std::string        last_clip_dir_;
    std::string        last_clip_tag_;
    std::int64_t       last_clip_wall_ms_{0};
    std::string        last_error_;

    std::mutex              ui_cb_mu_;
    std::function<void()>   on_update_;

    // Background writer thread state
    std::mutex              q_mu_;
    std::condition_variable q_cv_;
    std::condition_variable idle_cv_;
    std::deque<WriterCommand> queue_;
    bool                    worker_busy_{false};
    std::atomic<bool>       stop_worker_{false};
    std::jthread            worker_;

    // Active continuous session state (owned exclusively by worker thread)
    bool                   session_open_{false};
    std::string            session_dir_;
    std::string            session_root_dir_;
    RecorderSessionQuality session_quality_{RecorderSessionQuality::compact_16k_mono};
    int                    session_chunk_sec_{600};
    int                    session_max_disk_mb_{2048};
    SessionWavWriter       session_peer_wav_;
    SessionWavWriter       session_mic_wav_;
    std::ofstream          session_events_file_;
};

} // namespace vrctt::audio
