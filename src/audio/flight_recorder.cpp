#include "audio/flight_recorder.hpp"

#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>

namespace vrctt::audio {

namespace {

std::int64_t wall_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string format_timestamp_dir(std::int64_t wall_ms)
{
    const std::time_t tt = static_cast<std::time_t>(wall_ms / 1000);
    std::tm           tm_local{};
    ::localtime_s(&tm_local, &tt);
    const int ms = static_cast<int>(std::abs(wall_ms % 1000));
    return std::format("{:04d}-{:02d}-{:02d}_{:02d}-{:02d}-{:02d}_{:03d}",
                       tm_local.tm_year + 1900,
                       tm_local.tm_mon + 1,
                       tm_local.tm_mday,
                       tm_local.tm_hour,
                       tm_local.tm_min,
                       tm_local.tm_sec,
                       ms);
}

std::string sanitize_tag(std::string_view raw)
{
    std::string out;
    out.reserve(std::min<std::size_t>(raw.size(), 32));
    for (char ch : raw) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
            out.push_back(ch);
        } else if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else if (ch == ' ' || ch == '+') {
            if (!out.empty() && out.back() != '_') { out.push_back('_'); }
        }
        if (out.size() >= 32) { break; }
    }
    while (!out.empty() && (out.back() == '_' || out.back() == '-')) { out.pop_back(); }
    return out;
}

void write_u16_le(std::ostream& os, std::uint16_t v)
{
    const char b[2] = {
        static_cast<char>(v & 0xffu),
        static_cast<char>((v >> 8) & 0xffu),
    };
    os.write(b, 2);
}

void write_u32_le(std::ostream& os, std::uint32_t v)
{
    const char b[4] = {
        static_cast<char>(v & 0xffu),
        static_cast<char>((v >> 8) & 0xffu),
        static_cast<char>((v >> 16) & 0xffu),
        static_cast<char>((v >> 24) & 0xffu),
    };
    os.write(b, 4);
}

std::int16_t float_to_pcm16(float x) noexcept
{
    if (!std::isfinite(x)) { return 0; }
    const float clamped = std::clamp(x, -1.0f, 1.0f);
    const long  scaled  = std::lround(clamped * 32767.0f);
    return static_cast<std::int16_t>(std::clamp<long>(scaled, -32768, 32767));
}

std::uint64_t directory_size_bytes(const std::filesystem::path& dir)
{
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) { return 0; }
    std::uint64_t total = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (ec) { break; }
        std::error_code fec;
        if (entry.is_regular_file(fec) && !fec) {
            total += entry.file_size(fec);
        }
    }
    return total;
}

std::uint64_t count_immediate_subdirs(const std::filesystem::path& dir)
{
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) { return 0; }
    std::uint64_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) { break; }
        std::error_code dec;
        if (entry.is_directory(dec) && !dec) { ++count; }
    }
    return count;
}

} // namespace

float compute_stereo_correlation(std::span<const float> interleaved, int channels) noexcept
{
    if (channels < 2 || interleaved.size() < static_cast<std::size_t>(channels)) {
        return 1.0f;
    }
    const std::size_t frames = interleaved.size() / static_cast<std::size_t>(channels);
    double sum_ll = 0.0;
    double sum_rr = 0.0;
    double sum_lr = 0.0;
    for (std::size_t f = 0; f < frames; ++f) {
        const float l = interleaved[f * static_cast<std::size_t>(channels)];
        const float r = interleaved[f * static_cast<std::size_t>(channels) + 1];
        const double dl = std::isfinite(l) ? static_cast<double>(l) : 0.0;
        const double dr = std::isfinite(r) ? static_cast<double>(r) : 0.0;
        sum_ll += dl * dl;
        sum_rr += dr * dr;
        sum_lr += dl * dr;
    }
    const double denom = std::sqrt(sum_ll * sum_rr);
    if (denom <= 1e-12) { return 1.0f; }
    return static_cast<float>(std::clamp(sum_lr / denom, -1.0, 1.0));
}

bool write_wav_float32(std::string_view       utf8_path,
                       std::span<const float> interleaved,
                       int                    sample_rate,
                       int                    channels)
{
    if (sample_rate <= 0 || channels <= 0 || channels > 8) { return false; }
    const std::filesystem::path p{core::text::widen(utf8_path)};
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    if (!os) { return false; }

    const std::uint16_t ch         = static_cast<std::uint16_t>(channels);
    const std::uint32_t sr         = static_cast<std::uint32_t>(sample_rate);
    const std::uint16_t bps        = 32u;
    const std::uint16_t block_al   = static_cast<std::uint16_t>(ch * (bps / 8u));
    const std::uint32_t byte_rate  = sr * block_al;
    const std::uint64_t data_bytes = static_cast<std::uint64_t>(interleaved.size()) * sizeof(float);
    if (data_bytes > 0x7fffffffULL) { return false; }
    const std::uint32_t data_sz = static_cast<std::uint32_t>(data_bytes);
    const std::uint32_t frames  = static_cast<std::uint32_t>(interleaved.size() / static_cast<std::size_t>(channels));

    // RIFF header: WAVE (4) + fmt (8+18) + fact (8+4) + data (8+data_sz) = 50 + data_sz
    const std::uint32_t riff_sz = 4u + 26u + 12u + 8u + data_sz;
    os.write("RIFF", 4);
    write_u32_le(os, riff_sz);
    os.write("WAVE", 4);

    // fmt chunk (IEEE Float = 3, cbSize = 0)
    os.write("fmt ", 4);
    write_u32_le(os, 18u);
    write_u16_le(os, 3u); // WAVE_FORMAT_IEEE_FLOAT
    write_u16_le(os, ch);
    write_u32_le(os, sr);
    write_u32_le(os, byte_rate);
    write_u16_le(os, block_al);
    write_u16_le(os, bps);
    write_u16_le(os, 0u); // cbSize

    // fact chunk (required by spec for non-PCM WAV)
    os.write("fact", 4);
    write_u32_le(os, 4u);
    write_u32_le(os, frames);

    // data chunk
    os.write("data", 4);
    write_u32_le(os, data_sz);
    if (!interleaved.empty()) {
        os.write(reinterpret_cast<const char*>(interleaved.data()), static_cast<std::streamsize>(data_sz));
    }
    os.flush();
    return static_cast<bool>(os);
}

bool write_wav_pcm16(std::string_view       utf8_path,
                     std::span<const float> interleaved,
                     int                    sample_rate,
                     int                    channels)
{
    if (sample_rate <= 0 || channels <= 0 || channels > 8) { return false; }
    const std::filesystem::path p{core::text::widen(utf8_path)};
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    if (!os) { return false; }

    const std::uint16_t ch         = static_cast<std::uint16_t>(channels);
    const std::uint32_t sr         = static_cast<std::uint32_t>(sample_rate);
    const std::uint16_t bps        = 16u;
    const std::uint16_t block_al   = static_cast<std::uint16_t>(ch * (bps / 8u));
    const std::uint32_t byte_rate  = sr * block_al;
    const std::uint64_t data_bytes = static_cast<std::uint64_t>(interleaved.size()) * sizeof(std::int16_t);
    if (data_bytes > 0x7fffffffULL) { return false; }
    const std::uint32_t data_sz = static_cast<std::uint32_t>(data_bytes);

    os.write("RIFF", 4);
    write_u32_le(os, 36u + data_sz);
    os.write("WAVE", 4);

    os.write("fmt ", 4);
    write_u32_le(os, 16u);
    write_u16_le(os, 1u); // WAVE_FORMAT_PCM
    write_u16_le(os, ch);
    write_u32_le(os, sr);
    write_u32_le(os, byte_rate);
    write_u16_le(os, block_al);
    write_u16_le(os, bps);

    os.write("data", 4);
    write_u32_le(os, data_sz);

    if (!interleaved.empty()) {
        std::vector<std::int16_t> pcm(interleaved.size());
        for (std::size_t i = 0; i < interleaved.size(); ++i) {
            pcm[i] = float_to_pcm16(interleaved[i]);
        }
        os.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data_sz));
    }
    os.flush();
    return static_cast<bool>(os);
}

// ============================================================================
// RingChannel
// ============================================================================

void FlightRecorder::RingChannel::reset_for_format(int sr, int ch, int seconds)
{
    sample_rate   = std::clamp(sr, 8000, 192000);
    channels      = std::clamp(ch, 1, 8);
    const int sec = std::clamp(seconds, 5, 180);
    cap_frames    = static_cast<std::size_t>(sample_rate) * static_cast<std::size_t>(sec);
    write_frame   = 0;
    filled_frames = 0;
    data.assign(cap_frames * static_cast<std::size_t>(channels), 0.0f);
}

void FlightRecorder::RingChannel::clear_storage()
{
    sample_rate   = 0;
    channels      = 0;
    cap_frames    = 0;
    write_frame   = 0;
    filled_frames = 0;
    data.clear();
    data.shrink_to_fit();
}

void FlightRecorder::RingChannel::push(std::span<const float> interleaved,
                                       int                    sr,
                                       int                    ch,
                                       int                    seconds,
                                       std::int64_t           wall_ms)
{
    if (sr <= 0 || ch <= 0 || interleaved.empty()) { return; }
    const std::size_t ch_u   = static_cast<std::size_t>(ch);
    const std::size_t frames = interleaved.size() / ch_u;
    if (frames == 0) { return; }

    const std::size_t want_cap = static_cast<std::size_t>(std::clamp(sr, 8000, 192000)) *
                                 static_cast<std::size_t>(std::clamp(seconds, 5, 180));
    if (sample_rate != sr || channels != ch || cap_frames != want_cap || data.empty()) {
        reset_for_format(sr, ch, seconds);
    }

    last_wall_ms = wall_ms;
    total_frames += frames;

    // If incoming chunk is larger than the entire ring, keep only the newest `cap_frames`.
    std::size_t src_frame_offset = 0;
    std::size_t frames_to_copy   = frames;
    if (frames_to_copy >= cap_frames) {
        src_frame_offset = frames_to_copy - cap_frames;
        frames_to_copy   = cap_frames;
        write_frame      = 0;
        filled_frames    = 0;
    }

    std::size_t remaining = frames_to_copy;
    while (remaining > 0) {
        const std::size_t avail = cap_frames - write_frame;
        const std::size_t n     = std::min(remaining, avail);
        std::memcpy(data.data() + write_frame * ch_u,
                    interleaved.data() + src_frame_offset * ch_u,
                    n * ch_u * sizeof(float));
        write_frame = (write_frame + n) % cap_frames;
        src_frame_offset += n;
        remaining -= n;
    }
    filled_frames = std::min(cap_frames, filled_frames + frames_to_copy);
}

void FlightRecorder::RingChannel::push_silence(std::size_t  frames,
                                               int          sr,
                                               int          ch,
                                               int          seconds,
                                               std::int64_t wall_ms)
{
    if (frames == 0 || sr <= 0 || ch <= 0) { return; }
    const std::size_t ch_u     = static_cast<std::size_t>(ch);
    const std::size_t want_cap = static_cast<std::size_t>(std::clamp(sr, 8000, 192000)) *
                                 static_cast<std::size_t>(std::clamp(seconds, 5, 180));
    if (sample_rate != sr || channels != ch || cap_frames != want_cap || data.empty()) {
        reset_for_format(sr, ch, seconds);
    }

    last_wall_ms = wall_ms;
    total_frames += frames;

    std::size_t remaining = std::min(frames, cap_frames);
    if (frames >= cap_frames) {
        std::fill(data.begin(), data.end(), 0.0f);
        write_frame   = 0;
        filled_frames = cap_frames;
        return;
    }
    while (remaining > 0) {
        const std::size_t avail = cap_frames - write_frame;
        const std::size_t n     = std::min(remaining, avail);
        std::fill_n(data.data() + write_frame * ch_u, n * ch_u, 0.0f);
        write_frame = (write_frame + n) % cap_frames;
        remaining -= n;
    }
    filled_frames = std::min(cap_frames, filled_frames + frames);
}

void FlightRecorder::RingChannel::extract_linear(std::vector<float>& out) const
{
    out.clear();
    if (filled_frames == 0 || channels <= 0 || data.empty()) { return; }
    const std::size_t ch_u = static_cast<std::size_t>(channels);
    out.resize(filled_frames * ch_u);

    const std::size_t start_frame = (filled_frames < cap_frames) ? 0u : write_frame;
    const std::size_t first_part  = std::min(filled_frames, cap_frames - start_frame);
    std::memcpy(out.data(), data.data() + start_frame * ch_u, first_part * ch_u * sizeof(float));
    const std::size_t second_part = filled_frames - first_part;
    if (second_part > 0) {
        std::memcpy(out.data() + first_part * ch_u, data.data(), second_part * ch_u * sizeof(float));
    }
}

// ============================================================================
// SessionWavWriter
// ============================================================================

bool FlightRecorder::SessionWavWriter::open_next_part(std::string_view dir,
                                                      std::string_view prefix,
                                                      int              sr,
                                                      int              ch)
{
    close();
    ++part_index;
    sample_rate        = sr;
    channels           = ch;
    frames_in_part     = 0;
    frames_since_flush = 0;

    path = core::paths::join(dir, std::format("{}_part{:03d}.wav", prefix, part_index));
    const std::filesystem::path p{core::text::widen(path)};
    file.open(p, std::ios::binary | std::ios::trunc);
    if (!file) { return false; }

    const std::uint16_t ch_u      = static_cast<std::uint16_t>(ch);
    const std::uint32_t sr_u      = static_cast<std::uint32_t>(sr);
    const std::uint16_t block_al  = static_cast<std::uint16_t>(ch_u * 2u);
    const std::uint32_t byte_rate = sr_u * block_al;

    file.write("RIFF", 4);
    write_u32_le(file, 36u);
    file.write("WAVE", 4);
    file.write("fmt ", 4);
    write_u32_le(file, 16u);
    write_u16_le(file, 1u); // PCM16
    write_u16_le(file, ch_u);
    write_u32_le(file, sr_u);
    write_u32_le(file, byte_rate);
    write_u16_le(file, block_al);
    write_u16_le(file, 16u);
    file.write("data", 4);
    write_u32_le(file, 0u);
    file.flush();
    return static_cast<bool>(file);
}

void FlightRecorder::SessionWavWriter::write_pcm16_frames(std::span<const float> samples,
                                                          int                    src_sr,
                                                          int                    src_ch,
                                                          RecorderSessionQuality quality,
                                                          std::string_view       dir,
                                                          std::string_view       prefix,
                                                          int                    max_chunk_sec)
{
    if (samples.empty() || src_sr <= 0 || src_ch <= 0) { return; }

    int                    out_sr = src_sr;
    int                    out_ch = src_ch;
    std::span<const float> ready  = samples;

    if (quality == RecorderSessionQuality::compact_16k_mono) {
        out_sr = 16000;
        out_ch = 1;
        const std::size_t in_frames = samples.size() / static_cast<std::size_t>(src_ch);
        mono_scratch.resize(in_frames);
        const float inv_ch = 1.0f / static_cast<float>(src_ch);
        for (std::size_t f = 0; f < in_frames; ++f) {
            float sum = 0.0f;
            for (int c = 0; c < src_ch; ++c) {
                sum += samples[f * static_cast<std::size_t>(src_ch) + static_cast<std::size_t>(c)];
            }
            mono_scratch[f] = std::clamp(sum * inv_ch, -1.0f, 1.0f);
        }
        if (src_sr != 16000) {
            if (!resampler_ready || sample_rate != 16000) {
                resampler.configure(src_sr, 16000);
                resampler_ready = true;
            }
            resampled_scratch.clear();
            resampler.process(mono_scratch, resampled_scratch);
            ready = resampled_scratch;
        } else {
            ready = mono_scratch;
        }
    } else {
        // Hi-res native rate, preserve up to stereo (2 ch)
        out_sr = src_sr;
        out_ch = std::min(src_ch, 2);
        if (src_ch > 2) {
            const std::size_t in_frames = samples.size() / static_cast<std::size_t>(src_ch);
            mono_scratch.resize(in_frames * 2u);
            for (std::size_t f = 0; f < in_frames; ++f) {
                mono_scratch[f * 2u]      = samples[f * static_cast<std::size_t>(src_ch)];
                mono_scratch[f * 2u + 1u] = samples[f * static_cast<std::size_t>(src_ch) + 1u];
            }
            ready = mono_scratch;
        }
    }

    if (ready.empty()) { return; }

    const std::uint64_t chunk_frame_limit =
        static_cast<std::uint64_t>(out_sr) * static_cast<std::uint64_t>(std::clamp(max_chunk_sec, 30, 3600));
    const bool format_changed = file.is_open() && (sample_rate != out_sr || channels != out_ch);
    const bool chunk_full     = file.is_open() && (frames_in_part >= chunk_frame_limit);
    if (!file.is_open() || format_changed || chunk_full) {
        if (!open_next_part(dir, prefix, out_sr, out_ch)) { return; }
    }

    pcm_scratch.resize(ready.size());
    for (std::size_t i = 0; i < ready.size(); ++i) {
        pcm_scratch[i] = float_to_pcm16(ready[i]);
    }
    const std::size_t bytes = pcm_scratch.size() * sizeof(std::int16_t);
    file.write(reinterpret_cast<const char*>(pcm_scratch.data()), static_cast<std::streamsize>(bytes));

    const std::uint64_t written_frames = ready.size() / static_cast<std::size_t>(out_ch);
    frames_in_part += written_frames;
    total_frames += written_frames;
    frames_since_flush += written_frames;

    // Patch WAV header roughly every 2 seconds so audio stays valid even on unexpected process termination.
    if (frames_since_flush >= static_cast<std::uint64_t>(out_sr) * 2ULL) {
        patch_header();
        frames_since_flush = 0;
    }
}

void FlightRecorder::SessionWavWriter::patch_header()
{
    if (!file.is_open()) { return; }
    const std::uint64_t data_bytes = frames_in_part * static_cast<std::uint64_t>(channels) * sizeof(std::int16_t);
    const std::uint32_t data_sz    = static_cast<std::uint32_t>(std::min<std::uint64_t>(data_bytes, 0x7fffffffULL));
    const std::uint32_t riff_sz    = 36u + data_sz;

    file.seekp(4, std::ios::beg);
    write_u32_le(file, riff_sz);
    file.seekp(40, std::ios::beg);
    write_u32_le(file, data_sz);
    file.seekp(0, std::ios::end);
    file.flush();
}

void FlightRecorder::SessionWavWriter::close()
{
    if (file.is_open()) {
        patch_header();
        file.close();
    }
    resampler_ready = false;
}

// ============================================================================
// FlightRecorder
// ============================================================================

FlightRecorder::FlightRecorder()
{
    worker_ = std::jthread{[this] { worker_loop(); }};
}

FlightRecorder::~FlightRecorder()
{
    stop();
}

void FlightRecorder::set_on_update(std::function<void()> cb)
{
    const std::lock_guard lock{ui_cb_mu_};
    on_update_ = std::move(cb);
}

void FlightRecorder::notify_ui()
{
    std::function<void()> cb;
    {
        const std::lock_guard lock{ui_cb_mu_};
        cb = on_update_;
    }
    if (cb) { cb(); }
}

void FlightRecorder::sync_tap_atomics_locked() noexcept
{
    const bool active = cfg_.ring_enabled || session_requested_;
    peer_tap_active_.store(active, std::memory_order_release);
    mic_tap_active_.store(active && cfg_.include_mic, std::memory_order_release);
}

void FlightRecorder::configure(const FlightRecorderConfig& cfg)
{
    bool root_changed = false;
    {
        const std::lock_guard lock{mu_};
        root_changed        = (cfg_.root_dir != cfg.root_dir);
        const bool was_ring = cfg_.ring_enabled;
        const bool was_mic  = cfg_.include_mic;

        cfg_                  = cfg;
        cfg_.ring_seconds     = std::clamp(cfg_.ring_seconds, 15, 90);
        cfg_.max_disk_mb      = std::clamp(cfg_.max_disk_mb, 128, 65536);
        cfg_.session_chunk_sec = std::clamp(cfg_.session_chunk_sec, 30, 3600);

        if (!cfg_.ring_enabled && was_ring) {
            peer_ring_.clear_storage();
            mic_ring_.clear_storage();
            vad_ring_.clear();
            event_ring_.clear();
        } else if (!cfg_.include_mic && was_mic) {
            mic_ring_.clear_storage();
        }
        sync_tap_atomics_locked();
    }

    if (root_changed && !cfg.root_dir.empty()) {
        refresh_disk_stats_async();
    }
    notify_ui();
}

void FlightRecorder::stop()
{
    stop_session();
    stop_worker_.store(true, std::memory_order_release);
    q_cv_.notify_all();
    if (worker_.joinable()) { worker_.join(); }
    {
        const std::lock_guard lock{mu_};
        peer_ring_.clear_storage();
        mic_ring_.clear_storage();
        vad_ring_.clear();
        event_ring_.clear();
        cfg_.ring_enabled  = false;
        session_requested_ = false;
        sync_tap_atomics_locked();
    }
}

void FlightRecorder::push_raw_peer(std::span<const float> interleaved, int sample_rate, int channels)
{
    if (!peer_tap_active_.load(std::memory_order_acquire) || interleaved.empty() || sample_rate <= 0 || channels <= 0) {
        return;
    }

    if (channels >= 2) {
        last_peer_stereo_corr_.store(compute_stereo_correlation(interleaved, channels), std::memory_order_relaxed);
    } else {
        last_peer_stereo_corr_.store(1.0f, std::memory_order_relaxed);
    }

    bool need_session = false;
    {
        const std::lock_guard lock{mu_};
        if (cfg_.ring_enabled) {
            peer_ring_.push(interleaved, sample_rate, channels, cfg_.ring_seconds, wall_now_ms());
        }
        need_session = session_requested_;
    }

    if (need_session) {
        WriterCommand cmd{};
        cmd.kind              = WriterCommand::Kind::session_audio;
        cmd.audio.is_mic      = false;
        cmd.audio.sample_rate = sample_rate;
        cmd.audio.channels    = channels;
        cmd.audio.interleaved.assign(interleaved.begin(), interleaved.end());
        {
            const std::lock_guard qlock{q_mu_};
            // Bound audio backlog to ~128 packets (~2.5s) if disk stalls; never drop control commands.
            std::size_t audio_queued = 0;
            for (const auto& c : queue_) {
                if (c.kind == WriterCommand::Kind::session_audio) { ++audio_queued; }
            }
            if (audio_queued >= 128) {
                for (auto it = queue_.begin(); it != queue_.end(); ++it) {
                    if (it->kind == WriterCommand::Kind::session_audio) {
                        queue_.erase(it);
                        break;
                    }
                }
            }
            queue_.push_back(std::move(cmd));
        }
        q_cv_.notify_one();
    }
}

void FlightRecorder::push_raw_mic(std::span<const float> interleaved, int sample_rate, int channels, bool muted)
{
    if (!mic_tap_active_.load(std::memory_order_acquire) || interleaved.empty() || sample_rate <= 0 || channels <= 0) {
        return;
    }

    const std::size_t frames = interleaved.size() / static_cast<std::size_t>(channels);
    bool need_session = false;
    {
        const std::lock_guard lock{mu_};
        if (!cfg_.include_mic) { return; }
        if (cfg_.ring_enabled) {
            if (muted) {
                mic_ring_.push_silence(frames, sample_rate, channels, cfg_.ring_seconds, wall_now_ms());
            } else {
                mic_ring_.push(interleaved, sample_rate, channels, cfg_.ring_seconds, wall_now_ms());
            }
        }
        need_session = session_requested_;
    }

    if (need_session) {
        WriterCommand cmd{};
        cmd.kind              = WriterCommand::Kind::session_audio;
        cmd.audio.is_mic      = true;
        cmd.audio.sample_rate = sample_rate;
        cmd.audio.channels    = channels;
        if (muted) {
            cmd.audio.interleaved.assign(interleaved.size(), 0.0f);
        } else {
            cmd.audio.interleaved.assign(interleaved.begin(), interleaved.end());
        }
        {
            const std::lock_guard qlock{q_mu_};
            std::size_t audio_queued = 0;
            for (const auto& c : queue_) {
                if (c.kind == WriterCommand::Kind::session_audio) { ++audio_queued; }
            }
            if (audio_queued >= 128) {
                for (auto it = queue_.begin(); it != queue_.end(); ++it) {
                    if (it->kind == WriterCommand::Kind::session_audio) {
                        queue_.erase(it);
                        break;
                    }
                }
            }
            queue_.push_back(std::move(cmd));
        }
        q_cv_.notify_one();
    }
}

void FlightRecorder::record_vad_frame(bool is_mic, float rms, float vad_prob, bool in_speech)
{
    if (!peer_tap_active_.load(std::memory_order_acquire)) { return; }
    const std::lock_guard lock{mu_};
    if (!cfg_.ring_enabled) { return; }
    if (is_mic && !cfg_.include_mic) { return; }

    VadFrameTelemetry t{};
    t.wall_ms     = wall_now_ms();
    t.is_mic      = is_mic;
    t.rms         = rms;
    t.vad_prob    = vad_prob;
    t.in_speech   = in_speech;
    t.stereo_corr = is_mic ? 1.0f : last_peer_stereo_corr_.load(std::memory_order_relaxed);

    const std::size_t max_entries = static_cast<std::size_t>(cfg_.ring_seconds + 6) * (cfg_.include_mic ? 68u : 36u);
    while (vad_ring_.size() >= max_entries) {
        vad_ring_.pop_front();
    }
    vad_ring_.push_back(t);
}

void FlightRecorder::record_event(PipelineEventRecord ev)
{
    if (!peer_tap_active_.load(std::memory_order_acquire)) { return; }
    if (ev.wall_ms <= 0) { ev.wall_ms = wall_now_ms(); }

    bool need_session = false;
    {
        const std::lock_guard lock{mu_};
        if (cfg_.ring_enabled) {
            while (event_ring_.size() >= 128) {
                event_ring_.pop_front();
            }
            event_ring_.push_back(ev);
        }
        need_session = session_requested_;
    }

    if (need_session) {
        WriterCommand cmd{};
        cmd.kind  = WriterCommand::Kind::session_event;
        cmd.event = std::move(ev);
        {
            const std::lock_guard qlock{q_mu_};
            queue_.push_back(std::move(cmd));
        }
        q_cv_.notify_one();
    }
}

bool FlightRecorder::save_incident_clip(std::string tag, core::Json settings_snapshot)
{
    IncidentWriteJob job{};
    job.clip_wall_ms      = wall_now_ms();
    job.tag               = sanitize_tag(tag);
    job.settings_snapshot = std::move(settings_snapshot);

    {
        const std::lock_guard lock{mu_};
        if (!cfg_.ring_enabled || cfg_.root_dir.empty()) { return false; }
        if (peer_ring_.filled_frames == 0 && (!cfg_.include_mic || mic_ring_.filled_frames == 0)) {
            return false;
        }
        job.root_dir = cfg_.root_dir;
        job.peer_sr  = peer_ring_.sample_rate;
        job.peer_ch  = peer_ring_.channels;
        peer_ring_.extract_linear(job.peer_samples);

        if (cfg_.include_mic && mic_ring_.filled_frames > 0) {
            job.mic_sr = mic_ring_.sample_rate;
            job.mic_ch = mic_ring_.channels;
            mic_ring_.extract_linear(job.mic_samples);
        }

        const std::int64_t cutoff_ms = job.clip_wall_ms - static_cast<std::int64_t>(cfg_.ring_seconds + 2) * 1000;
        for (const auto& f : vad_ring_) {
            if (f.wall_ms >= cutoff_ms) { job.vad_frames.push_back(f); }
        }
        for (const auto& e : event_ring_) {
            if (e.wall_ms >= cutoff_ms) { job.events.push_back(e); }
        }
    }

    WriterCommand cmd{};
    cmd.kind     = WriterCommand::Kind::save_incident;
    cmd.incident = std::move(job);
    {
        const std::lock_guard qlock{q_mu_};
        queue_.push_back(std::move(cmd));
    }
    q_cv_.notify_one();
    return true;
}

bool FlightRecorder::tag_last_incident(std::string tag)
{
    std::string clip_dir;
    {
        const std::lock_guard slock{status_mu_};
        clip_dir = last_clip_dir_;
    }
    if (clip_dir.empty()) { return false; }

    WriterCommand cmd{};
    cmd.kind       = WriterCommand::Kind::tag_incident;
    cmd.target_dir = std::move(clip_dir);
    cmd.tag        = sanitize_tag(tag);
    {
        const std::lock_guard qlock{q_mu_};
        queue_.push_back(std::move(cmd));
    }
    q_cv_.notify_one();
    return true;
}

bool FlightRecorder::start_session(core::Json settings_snapshot)
{
    WriterCommand cmd{};
    cmd.kind = WriterCommand::Kind::start_session;
    cmd.meta = std::move(settings_snapshot);

    {
        const std::lock_guard lock{mu_};
        if (session_requested_ || cfg_.root_dir.empty()) { return false; }
        session_requested_     = true;
        session_start_wall_ms_ = wall_now_ms();
        cmd.target_dir         = cfg_.root_dir;
        cmd.quality            = cfg_.session_quality;
        cmd.max_disk_mb        = cfg_.max_disk_mb;
        cmd.chunk_sec          = cfg_.session_chunk_sec;
        sync_tap_atomics_locked();
    }

    {
        const std::lock_guard qlock{q_mu_};
        queue_.push_back(std::move(cmd));
    }
    q_cv_.notify_one();
    notify_ui();
    return true;
}

void FlightRecorder::stop_session()
{
    bool was_active = false;
    {
        const std::lock_guard lock{mu_};
        was_active             = session_requested_;
        session_requested_     = false;
        session_start_wall_ms_ = 0;
        sync_tap_atomics_locked();
    }
    if (!was_active) { return; }

    WriterCommand cmd{};
    cmd.kind = WriterCommand::Kind::stop_session;
    {
        const std::lock_guard qlock{q_mu_};
        queue_.push_back(std::move(cmd));
    }
    q_cv_.notify_one();
    notify_ui();
}

void FlightRecorder::refresh_disk_stats_async()
{
    std::string root;
    {
        const std::lock_guard lock{mu_};
        root = cfg_.root_dir;
    }
    if (root.empty()) { return; }

    WriterCommand cmd{};
    cmd.kind       = WriterCommand::Kind::refresh_stats;
    cmd.target_dir = std::move(root);
    {
        const std::lock_guard qlock{q_mu_};
        queue_.push_back(std::move(cmd));
    }
    q_cv_.notify_one();
}

void FlightRecorder::delete_all_recordings_async()
{
    stop_session();
    std::string root;
    {
        const std::lock_guard lock{mu_};
        root = cfg_.root_dir;
        peer_ring_.filled_frames = 0;
        peer_ring_.write_frame   = 0;
        mic_ring_.filled_frames  = 0;
        mic_ring_.write_frame    = 0;
        vad_ring_.clear();
        event_ring_.clear();
    }
    if (root.empty()) { return; }

    WriterCommand cmd{};
    cmd.kind       = WriterCommand::Kind::delete_all;
    cmd.target_dir = std::move(root);
    {
        const std::lock_guard qlock{q_mu_};
        queue_.push_back(std::move(cmd));
    }
    q_cv_.notify_one();
}

void FlightRecorder::wait_idle_for_tests()
{
    std::unique_lock lock{q_mu_};
    idle_cv_.wait(lock, [&] { return queue_.empty() && !worker_busy_; });
}

FlightRecorderStatus FlightRecorder::status() const
{
    FlightRecorderStatus st{};
    {
        const std::lock_guard lock{mu_};
        st.ring_enabled     = cfg_.ring_enabled;
        st.session_active   = session_requested_;
        st.include_mic      = cfg_.include_mic;
        st.peer_sample_rate = peer_ring_.sample_rate;
        st.peer_channels    = peer_ring_.channels;
        st.mic_sample_rate  = mic_ring_.sample_rate;
        st.mic_channels     = mic_ring_.channels;
        if (peer_ring_.sample_rate > 0) {
            st.peer_ring_sec = static_cast<float>(peer_ring_.filled_frames) / static_cast<float>(peer_ring_.sample_rate);
        }
        if (mic_ring_.sample_rate > 0) {
            st.mic_ring_sec = static_cast<float>(mic_ring_.filled_frames) / static_cast<float>(mic_ring_.sample_rate);
        }
        if (session_requested_ && session_start_wall_ms_ > 0) {
            st.session_elapsed_sec = static_cast<double>(std::max<std::int64_t>(0, wall_now_ms() - session_start_wall_ms_)) / 1000.0;
        }
    }
    {
        const std::lock_guard slock{status_mu_};
        st.incidents_count    = incidents_count_;
        st.sessions_count     = sessions_count_;
        st.disk_used_mb       = disk_used_mb_;
        st.active_session_dir = active_session_dir_;
        st.last_clip_dir      = last_clip_dir_;
        st.last_clip_tag      = last_clip_tag_;
        st.last_clip_wall_ms  = last_clip_wall_ms_;
        st.last_error         = last_error_;
    }
    return st;
}

// ============================================================================
// Background Writer Thread
// ============================================================================

void FlightRecorder::worker_loop()
{
    while (true) {
        WriterCommand cmd;
        {
            std::unique_lock lock{q_mu_};
            worker_busy_ = false;
            if (queue_.empty()) { idle_cv_.notify_all(); }
            q_cv_.wait(lock, [&] { return stop_worker_.load(std::memory_order_acquire) || !queue_.empty(); });
            if (queue_.empty() && stop_worker_.load(std::memory_order_acquire)) { break; }
            cmd = std::move(queue_.front());
            queue_.pop_front();
            worker_busy_ = true;
        }

        switch (cmd.kind) {
        case WriterCommand::Kind::save_incident:
            handle_save_incident(cmd.incident);
            break;
        case WriterCommand::Kind::tag_incident:
            handle_tag_incident(cmd.target_dir, cmd.tag);
            break;
        case WriterCommand::Kind::start_session:
            handle_start_session(cmd);
            break;
        case WriterCommand::Kind::stop_session:
            handle_stop_session();
            break;
        case WriterCommand::Kind::session_audio:
            handle_session_audio(cmd);
            break;
        case WriterCommand::Kind::session_event:
            handle_session_event(cmd.event);
            break;
        case WriterCommand::Kind::refresh_stats:
            scan_disk_stats(cmd.target_dir);
            notify_ui();
            break;
        case WriterCommand::Kind::delete_all: {
            handle_stop_session();
            std::error_code ec;
            const std::filesystem::path inc{core::text::widen(core::paths::join(cmd.target_dir, "incidents"))};
            const std::filesystem::path ses{core::text::widen(core::paths::join(cmd.target_dir, "sessions"))};
            if (std::filesystem::exists(inc, ec)) { std::filesystem::remove_all(inc, ec); }
            if (std::filesystem::exists(ses, ec)) { std::filesystem::remove_all(ses, ec); }
            {
                const std::lock_guard slock{status_mu_};
                last_clip_dir_.clear();
                last_clip_tag_.clear();
                last_clip_wall_ms_ = 0;
                last_error_.clear();
            }
            scan_disk_stats(cmd.target_dir);
            core::log::info("REC", "Deleted all local audio recordings under {}", cmd.target_dir);
            notify_ui();
            break;
        }
        }
    }

    handle_stop_session();
}

void FlightRecorder::handle_save_incident(const IncidentWriteJob& job)
{
    const std::string inc_root = core::paths::join(job.root_dir, "incidents");
    std::string       folder   = format_timestamp_dir(job.clip_wall_ms);
    if (!job.tag.empty()) { folder += "_" + job.tag; }
    const std::string clip_dir = core::paths::join(inc_root, folder);

    if (!core::paths::ensure_dir(clip_dir)) {
        const std::lock_guard slock{status_mu_};
        last_error_ = "Failed to create incident folder";
        notify_ui();
        return;
    }

    std::string peer_wav_name;
    std::string mic_wav_name;
    bool        wrote_any = false;

    if (!job.peer_samples.empty() && job.peer_sr > 0 && job.peer_ch > 0) {
        peer_wav_name = std::format("peer_raw_{}Hz_{}ch_f32.wav", job.peer_sr, job.peer_ch);
        const std::string ppath = core::paths::join(clip_dir, peer_wav_name);
        if (write_wav_float32(ppath, job.peer_samples, job.peer_sr, job.peer_ch)) {
            wrote_any = true;
        } else {
            peer_wav_name.clear();
        }
    }

    if (!job.mic_samples.empty() && job.mic_sr > 0 && job.mic_ch > 0) {
        mic_wav_name = std::format("mic_raw_{}Hz_{}ch_f32.wav", job.mic_sr, job.mic_ch);
        const std::string mpath = core::paths::join(clip_dir, mic_wav_name);
        if (write_wav_float32(mpath, job.mic_samples, job.mic_sr, job.mic_ch)) {
            wrote_any = true;
        } else {
            mic_wav_name.clear();
        }
    }

    // Build snapshot.json
    core::Json root = core::Json::object();
    root.set("schema_version", 1);
    root.set("kind", "incident_clip");
    root.set("clip_wall_ms", job.clip_wall_ms);
    root.set("tag", job.tag);

    core::Json audio_j = core::Json::object();
    if (!peer_wav_name.empty()) {
        core::Json pj = core::Json::object();
        pj.set("file", peer_wav_name);
        pj.set("sample_rate", job.peer_sr);
        pj.set("channels", job.peer_ch);
        pj.set("format", "ieee_float32");
        const std::size_t frames = job.peer_samples.size() / static_cast<std::size_t>(job.peer_ch);
        pj.set("frames", static_cast<std::int64_t>(frames));
        pj.set("duration_sec", static_cast<double>(frames) / static_cast<double>(job.peer_sr));
        audio_j.set("peer", std::move(pj));
    }
    if (!mic_wav_name.empty()) {
        core::Json mj = core::Json::object();
        mj.set("file", mic_wav_name);
        mj.set("sample_rate", job.mic_sr);
        mj.set("channels", job.mic_ch);
        mj.set("format", "ieee_float32");
        const std::size_t frames = job.mic_samples.size() / static_cast<std::size_t>(job.mic_ch);
        mj.set("frames", static_cast<std::int64_t>(frames));
        mj.set("duration_sec", static_cast<double>(frames) / static_cast<double>(job.mic_sr));
        audio_j.set("mic", std::move(mj));
    }
    root.set("audio", std::move(audio_j));
    root.set("settings", job.settings_snapshot);

    core::Json evs = core::Json::array();
    for (const auto& e : job.events) {
        core::Json ej = core::Json::object();
        ej.set("wall_ms", e.wall_ms);
        ej.set("t_rel_ms", e.wall_ms - job.clip_wall_ms);
        ej.set("kind", e.kind);
        ej.set("stream", e.stream);
        ej.set("text", e.text);
        if (!e.translated.empty()) { ej.set("translated", e.translated); }
        if (!e.detail.empty()) { ej.set("detail", e.detail); }
        if (e.elapsed_ms > 0.0) { ej.set("elapsed_ms", e.elapsed_ms); }
        evs.push(std::move(ej));
    }
    root.set("events", std::move(evs));

    // Compact VAD/RMS/Stereo correlation trace
    core::Json vad_j = core::Json::array();
    for (const auto& f : job.vad_frames) {
        core::Json fj = core::Json::object();
        fj.set("t_rel_ms", f.wall_ms - job.clip_wall_ms);
        fj.set("s", f.is_mic ? "m" : "p");
        fj.set("rms", static_cast<double>(f.rms));
        fj.set("p", static_cast<double>(f.vad_prob));
        fj.set("sp", f.in_speech);
        if (!f.is_mic) { fj.set("sc", static_cast<double>(f.stereo_corr)); }
        vad_j.push(std::move(fj));
    }
    root.set("vad_trace", std::move(vad_j));

    const std::string snap_path = core::paths::join(clip_dir, "snapshot.json");
    {
        std::ofstream os(std::filesystem::path{core::text::widen(snap_path)}, std::ios::binary | std::ios::trunc);
        if (os) {
            const std::string dumped = root.dump(true);
            os.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
            os.flush();
        }
    }

    {
        const std::lock_guard slock{status_mu_};
        if (wrote_any) {
            last_clip_dir_     = clip_dir;
            last_clip_tag_     = job.tag;
            last_clip_wall_ms_ = job.clip_wall_ms;
            last_error_.clear();
        } else {
            last_error_ = "Failed to write incident WAV file";
        }
    }

    scan_disk_stats(job.root_dir);
    core::log::info("REC", "Saved incident clip -> {} (peer={}, mic={})",
                    clip_dir,
                    peer_wav_name.empty() ? "none" : peer_wav_name,
                    mic_wav_name.empty() ? "none" : mic_wav_name);
    notify_ui();
}

void FlightRecorder::handle_tag_incident(std::string_view clip_dir, std::string_view tag)
{
    const std::string snap_path = core::paths::join(clip_dir, "snapshot.json");
    const std::filesystem::path p{core::text::widen(snap_path)};
    std::ifstream is(p, std::ios::binary);
    if (!is) { return; }
    std::string raw((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    is.close();

    auto parsed = core::Json::parse(raw);
    if (!parsed || !parsed->is_object()) { return; }
    parsed->set("tag", std::string{tag});

    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    if (os) {
        const std::string dumped = parsed->dump(true);
        os.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
        os.flush();
    }
    {
        const std::lock_guard slock{status_mu_};
        if (last_clip_dir_ == clip_dir) {
            last_clip_tag_ = std::string{tag};
        }
    }
    core::log::info("REC", "Tagged incident {} -> [{}]", clip_dir, tag);
    notify_ui();
}

void FlightRecorder::handle_start_session(const WriterCommand& cmd)
{
    handle_stop_session();
    session_peer_wav_.part_index   = 0;
    session_peer_wav_.total_frames = 0;
    session_mic_wav_.part_index    = 0;
    session_mic_wav_.total_frames  = 0;

    session_root_dir_    = cmd.target_dir;
    session_quality_     = cmd.quality;
    session_chunk_sec_   = std::clamp(cmd.chunk_sec, 30, 3600);
    session_max_disk_mb_ = std::clamp(cmd.max_disk_mb, 128, 65536);

    enforce_disk_quota(session_root_dir_, session_max_disk_mb_);

    const std::string ses_root = core::paths::join(session_root_dir_, "sessions");
    session_dir_               = core::paths::join(ses_root, format_timestamp_dir(wall_now_ms()));
    if (!core::paths::ensure_dir(session_dir_)) {
        const std::lock_guard slock{status_mu_};
        last_error_ = "Failed to create session recording folder";
        notify_ui();
        return;
    }

    // Write session_meta.json
    core::Json meta = core::Json::object();
    meta.set("schema_version", 1);
    meta.set("kind", "continuous_session");
    meta.set("started_wall_ms", wall_now_ms());
    meta.set("quality", session_quality_ == RecorderSessionQuality::hires_48k_stereo ? "48k_stereo_pcm16" : "16k_mono_pcm16");
    meta.set("chunk_seconds", session_chunk_sec_);
    meta.set("settings", cmd.meta);

    {
        const std::string mp = core::paths::join(session_dir_, "session_meta.json");
        std::ofstream os(std::filesystem::path{core::text::widen(mp)}, std::ios::binary | std::ios::trunc);
        if (os) {
            const std::string dumped = meta.dump(true);
            os.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
            os.flush();
        }
    }

    const std::string evp = core::paths::join(session_dir_, "events.jsonl");
    session_events_file_.open(std::filesystem::path{core::text::widen(evp)}, std::ios::binary | std::ios::app);
    session_open_ = true;

    {
        const std::lock_guard slock{status_mu_};
        active_session_dir_ = session_dir_;
        last_error_.clear();
    }
    scan_disk_stats(session_root_dir_);
    core::log::info("REC", "Started continuous session recording -> {}", session_dir_);
    notify_ui();
}

void FlightRecorder::handle_stop_session()
{
    if (!session_open_) { return; }
    session_peer_wav_.close();
    session_mic_wav_.close();
    if (session_events_file_.is_open()) {
        session_events_file_.flush();
        session_events_file_.close();
    }
    const std::string stopped_dir = session_dir_;
    const std::string root        = session_root_dir_;
    session_open_                 = false;
    session_dir_.clear();

    {
        const std::lock_guard slock{status_mu_};
        active_session_dir_.clear();
    }
    if (!root.empty()) {
        enforce_disk_quota(root, session_max_disk_mb_);
        scan_disk_stats(root);
    }
    core::log::info("REC", "Stopped continuous session recording -> {}", stopped_dir);
    notify_ui();
}

void FlightRecorder::handle_session_audio(const WriterCommand& cmd)
{
    if (!session_open_) { return; }
    SessionWavWriter& dst  = cmd.audio.is_mic ? session_mic_wav_ : session_peer_wav_;
    const int         prev = dst.part_index;
    dst.write_pcm16_frames(cmd.audio.interleaved,
                           cmd.audio.sample_rate,
                           cmd.audio.channels,
                           session_quality_,
                           session_dir_,
                           cmd.audio.is_mic ? "mic" : "peer",
                           session_chunk_sec_);
    if (dst.part_index != prev && prev > 0) {
        // Chunk rotated -> re-check disk quota so long sessions stay within budget.
        enforce_disk_quota(session_root_dir_, session_max_disk_mb_);
        scan_disk_stats(session_root_dir_);
        notify_ui();
    }
}

void FlightRecorder::handle_session_event(const PipelineEventRecord& ev)
{
    if (!session_open_ || !session_events_file_.is_open()) { return; }
    core::Json j = core::Json::object();
    j.set("wall_ms", ev.wall_ms);
    j.set("peer_total_frames", static_cast<std::int64_t>(session_peer_wav_.total_frames));
    j.set("peer_part", session_peer_wav_.part_index);
    j.set("peer_part_frames", static_cast<std::int64_t>(session_peer_wav_.frames_in_part));
    if (session_mic_wav_.part_index > 0) {
        j.set("mic_total_frames", static_cast<std::int64_t>(session_mic_wav_.total_frames));
    }
    j.set("kind", ev.kind);
    j.set("stream", ev.stream);
    j.set("text", ev.text);
    if (!ev.translated.empty()) { j.set("translated", ev.translated); }
    if (!ev.detail.empty()) { j.set("detail", ev.detail); }
    if (ev.elapsed_ms > 0.0) { j.set("elapsed_ms", ev.elapsed_ms); }

    const std::string line = j.dump(false) + "\n";
    session_events_file_.write(line.data(), static_cast<std::streamsize>(line.size()));
    session_events_file_.flush();
}

void FlightRecorder::enforce_disk_quota(std::string_view root_dir, int max_disk_mb)
{
    if (root_dir.empty() || max_disk_mb <= 0) { return; }
    const std::uint64_t limit_bytes = static_cast<std::uint64_t>(max_disk_mb) * 1024ULL * 1024ULL;
    const std::filesystem::path root_p{core::text::widen(root_dir)};
    std::uint64_t total_bytes = directory_size_bytes(root_p);
    if (total_bytes <= limit_bytes) { return; }

    const std::filesystem::path ses_p{core::text::widen(core::paths::join(root_dir, "sessions"))};
    std::error_code ec;
    if (!std::filesystem::exists(ses_p, ec)) { return; }

    std::vector<std::filesystem::path> dirs;
    for (const auto& entry : std::filesystem::directory_iterator(ses_p, ec)) {
        if (ec) { break; }
        std::error_code dec;
        if (entry.is_directory(dec) && !dec) {
            // Never delete the currently active recording session!
            const std::string entry_utf8 = core::text::narrow(entry.path().wstring());
            if (!session_dir_.empty() && entry_utf8 == session_dir_) { continue; }
            dirs.push_back(entry.path());
        }
    }
    std::sort(dirs.begin(), dirs.end()); // Oldest timestamp folder first

    for (const auto& d : dirs) {
        if (total_bytes <= limit_bytes) { break; }
        const std::uint64_t sz = directory_size_bytes(d);
        std::error_code rec;
        std::filesystem::remove_all(d, rec);
        if (!rec) {
            total_bytes = (total_bytes > sz) ? (total_bytes - sz) : 0;
            core::log::info("REC", "Disk quota ({} MB): pruned old session {}",
                            max_disk_mb, core::text::narrow(d.filename().wstring()));
        }
    }
}

void FlightRecorder::scan_disk_stats(std::string_view root_dir)
{
    if (root_dir.empty()) { return; }
    const std::filesystem::path root_p{core::text::widen(root_dir)};
    const std::filesystem::path inc_p{core::text::widen(core::paths::join(root_dir, "incidents"))};
    const std::filesystem::path ses_p{core::text::widen(core::paths::join(root_dir, "sessions"))};

    const std::uint64_t bytes = directory_size_bytes(root_p);
    const std::uint64_t inc_n = count_immediate_subdirs(inc_p);
    const std::uint64_t ses_n = count_immediate_subdirs(ses_p);

    const std::lock_guard slock{status_mu_};
    disk_used_mb_    = static_cast<double>(bytes) / (1024.0 * 1024.0);
    incidents_count_ = inc_n;
    sessions_count_  = ses_n;
}

} // namespace vrctt::audio
