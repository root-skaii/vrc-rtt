#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace vrctt::audio {

// 2nd-order Butterworth high-pass filter (removes <80 Hz desk rumble & plosives).
class HighPassFilter {
public:
    void configure(float sample_rate_hz, float cutoff_hz = 80.0f) noexcept;
    void reset() noexcept;
    void process_inplace(std::span<float> samples) noexcept;

private:
    float b0_{1.0f}, b1_{0.0f}, b2_{0.0f}, a1_{0.0f}, a2_{0.0f};
    float z1_{0.0f}, z2_{0.0f};
};

// Windowed-sinc resampler converting arbitrary input sample rates (e.g., 44100/48000/96000) to 16000 Hz mono float32.
class SincResampler {
public:
    void configure(int src_rate_hz, int dst_rate_hz = 16000);
    void reset() noexcept;

    // Resamples mono `in` and appends 16kHz output samples to `out`.
    void process(std::span<const float> in, std::vector<float>& out);

    [[nodiscard]] int src_rate() const noexcept { return src_rate_; }
    [[nodiscard]] int dst_rate() const noexcept { return dst_rate_; }

private:
    void build_filter_table();

    int                src_rate_{48000};
    int                dst_rate_{16000};
    double             step_{3.0};
    double             phase_{0.0};
    int                int_decim_{0}; // >0 when src_rate is an exact integer multiple of dst_rate
    std::vector<float> history_;
    std::vector<float> poly_table_;   // (k_phases + 1) * k_taps precomputed Kaiser-sinc kernel
    static constexpr int k_half_taps = 16;
    static constexpr int k_taps      = k_half_taps * 2;
    static constexpr int k_phases    = 256;
};

// Computes RMS and Peak amplitude in [0, 1].
struct LevelMetrics {
    float rms{};
    float peak{};
};

[[nodiscard]] LevelMetrics measure_levels(std::span<const float> samples) noexcept;

// Noise-floor-aware streaming Automatic Gain Control (16 kHz mono) designed to run BEFORE VAD.
// Tracks the slow ambient noise floor separately from speech bursts so whisper-quiet VRChat avatars
// (-40..-50 dBFS) are lifted smoothly into Silero VAD's sweet spot without amplifying steady background noise.
class StreamingAgc {
public:
    void configure(float target_rms = 0.095f, float max_gain = 10.0f) noexcept;
    void reset() noexcept;
    void process_inplace(std::span<float> samples_16k) noexcept;

    [[nodiscard]] float current_gain() const noexcept { return gain_; }
    [[nodiscard]] float noise_floor_rms() const noexcept { return noise_floor_; }

private:
    float target_rms_{0.095f};
    float max_gain_{10.0f};
    float noise_floor_{0.003f};
    float gain_{1.0f};
    int   hold_frames_{0};
    bool  bootstrapped_{false};
};

// Gently normalizes quiet speech segments toward target RMS without clipping.
void normalize_utterance(std::span<float> samples, float target_rms = 0.11f, float max_gain = 10.0f) noexcept;

} // namespace vrctt::audio
