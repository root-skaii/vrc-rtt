#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace vrctt::audio {

enum class NoiseSuppressionLevel : std::uint8_t {
    off      = 0, // Bypass
    hpf_only = 1, // 85 Hz 2nd-order Butterworth high-pass filter only (removes AC/fan rumble & DC)
    standard = 2, // 85 Hz HPF + adaptive spectral Wiener denoiser (balanced for natural voice)
    strong   = 3, // 85 Hz HPF + stronger spectral denoiser (noisy rooms / loud fans)
};

// Real-time 16 kHz mono noise suppressor:
//   Stage 1: 2nd-order Butterworth High-Pass Filter at 85 Hz (zero-latency biquad).
//   Stage 2: 256-sample (16 ms) Hann overlap-add spectral Wiener suppressor (128-sample / 8 ms hop)
//            with asymmetric noise-floor tracking and decision-directed a-priori SNR smoothing.
class NoiseSuppressor {
public:
    static constexpr std::size_t k_fft_size = 256;
    static constexpr std::size_t k_hop_size = 128;
    static constexpr std::size_t k_bins     = k_fft_size / 2 + 1; // 129 bins (DC .. Nyquist)

    NoiseSuppressor() noexcept;

    void set_level(NoiseSuppressionLevel level) noexcept;
    [[nodiscard]] NoiseSuppressionLevel level() const noexcept { return level_; }
    void reset() noexcept;

    // Processes `in` (16 kHz mono) and appends denoised samples to `out`.
    // In `off` / `hpf_only` mode, output length matches input length with zero buffering delay.
    // In `standard` / `strong` mode, emits aligned 128-sample (8 ms) frames.
    void process(std::span<const float> in, std::vector<float>& out);

private:
    void process_fft_frame(std::vector<float>& out);

    NoiseSuppressionLevel level_{NoiseSuppressionLevel::off};

    // 2nd-order Butterworth HPF @ 85 Hz, fs = 16000 Hz (Direct Form II Transposed)
    float b0_{}, b1_{}, b2_{}, a1_{}, a2_{};
    float z1_{0.0f}, z2_{0.0f};

    // STFT overlap-add buffers
    std::array<float, k_fft_size> window_{};
    std::array<float, k_fft_size> in_buf_{};
    std::size_t                   in_fill_{0};
    std::array<float, k_hop_size> ola_tail_{};

    // Per-bin spectral tracking
    std::array<float, k_bins> noise_psd_{};
    std::array<float, k_bins> prev_post_gain_{};
    std::array<float, k_bins> prev_mag2_{};
    std::uint32_t             frames_seen_{0};
};

// Real-time STFT Stereo Center-Focus spatial filter for crowded VRChat lobbies:
// In VRChat's 3D audio engine, the avatar you are directly facing is centered (L ~= R, low Side |L-R|),
// while off-axis crowd chatter and side soundpads carry strong Side energy (|L-R|).
// Uses a 512-point sqrt-Hann overlap-add STFT (~5.3 ms hop @ 48 kHz) to attenuate off-axis frequency bins
// by 6-15 dB while passing centered voices at unity gain (0 dB loss).
class StereoCenterFocus {
public:
    static constexpr std::size_t k_fft_size = 512;
    static constexpr std::size_t k_hop_size = 256;
    static constexpr std::size_t k_bins     = k_fft_size / 2 + 1;

    StereoCenterFocus() noexcept;

    // 0 = Off (bypass), 1 = Gentle (~8-10 dB side attenuation), 2 = Focused (~15 dB directional cone)
    void set_level(int level) noexcept;
    [[nodiscard]] int level() const noexcept { return level_; }
    void reset() noexcept;

    // Processes interleaved stereo (`channels >= 2`) applying `gain` and writes center-focused mono to `mono_out`.
    void process_stereo_to_mono(std::span<const float> interleaved,
                                int                    channels,
                                float                  gain,
                                std::vector<float>&    mono_out);

private:
    void process_fft_frame(float gain, std::vector<float>& mono_out);

    int                           level_{0};
    std::array<float, k_fft_size> window_{};
    std::array<float, k_fft_size> mid_buf_{};
    std::array<float, k_fft_size> side_buf_{};
    std::size_t                   in_fill_{0};
    std::array<float, k_hop_size> ola_tail_{};
    std::array<float, k_bins>     prev_gain_{};
};

} // namespace vrctt::audio
