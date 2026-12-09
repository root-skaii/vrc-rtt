#include "audio/noise_suppressor.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace vrctt::audio {

namespace {

struct Fft256Tables {
    static constexpr std::size_t N = NoiseSuppressor::k_fft_size;
    std::array<std::uint8_t, N>     bit_rev{};
    std::array<float, N / 2>        cos_fwd{};
    std::array<float, N / 2>        sin_fwd{};

    Fft256Tables() noexcept
    {
        for (std::size_t i = 0, j = 0; i < N; ++i) {
            bit_rev[i] = static_cast<std::uint8_t>(j);
            std::size_t bit = N >> 1;
            for (; j & bit; bit >>= 1) { j ^= bit; }
            j ^= bit;
        }
        for (std::size_t k = 0; k < N / 2; ++k) {
            const float angle = (-2.0f * std::numbers::pi_v<float>) * static_cast<float>(k) / static_cast<float>(N);
            cos_fwd[k]        = std::cos(angle);
            sin_fwd[k]        = std::sin(angle);
        }
    }
};

const Fft256Tables& fft_tables() noexcept
{
    static const Fft256Tables tbl;
    return tbl;
}

// In-place radix-2 Cooley-Tukey FFT for N = 256 using precomputed bit-reversal and twiddle tables.
void fft_256(std::array<float, NoiseSuppressor::k_fft_size>& re,
             std::array<float, NoiseSuppressor::k_fft_size>& im,
             bool inverse) noexcept
{
    constexpr std::size_t N   = NoiseSuppressor::k_fft_size;
    const auto&           tbl = fft_tables();

    for (std::size_t i = 1; i < N; ++i) {
        const std::size_t j = tbl.bit_rev[i];
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }

    const float sin_sign = inverse ? -1.0f : 1.0f;
    for (std::size_t len = 2; len <= N; len <<= 1) {
        const std::size_t half = len >> 1;
        const std::size_t step = N / len;
        for (std::size_t i = 0; i < N; i += len) {
            for (std::size_t j = 0; j < half; ++j) {
                const std::size_t tw = j * step;
                const float       wr = tbl.cos_fwd[tw];
                const float       wi = tbl.sin_fwd[tw] * sin_sign;
                const std::size_t u  = i + j;
                const std::size_t v  = u + half;
                const float       vr = re[v] * wr - im[v] * wi;
                const float       vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
            }
        }
    }

    if (inverse) {
        constexpr float inv_n = 1.0f / static_cast<float>(N);
        for (std::size_t i = 0; i < N; ++i) {
            re[i] *= inv_n;
            im[i] *= inv_n;
        }
    }
}

} // namespace

NoiseSuppressor::NoiseSuppressor() noexcept
{
    // 2nd-order Butterworth high-pass filter @ fc = 85 Hz, fs = 16000 Hz
    constexpr float fs = 16000.0f;
    constexpr float fc = 85.0f;
    const float     k  = std::tan(std::numbers::pi_v<float> * fc / fs);
    const float     k2 = k * k;
    const float     sq = std::numbers::sqrt2_v<float>;
    const float     norm = 1.0f / (1.0f + sq * k + k2);
    b0_ = 1.0f * norm;
    b1_ = -2.0f * norm;
    b2_ = 1.0f * norm;
    a1_ = 2.0f * (k2 - 1.0f) * norm;
    a2_ = (1.0f - sq * k + k2) * norm;

    // Sqrt-Hann window for perfect COLA reconstruction at 50% overlap (analysis + synthesis)
    for (std::size_t i = 0; i < k_fft_size; ++i) {
        const float hann = 0.5f * (1.0f - std::cos(2.0f * std::numbers::pi_v<float> * static_cast<float>(i) /
                                                   static_cast<float>(k_fft_size)));
        window_[i] = std::sqrt(std::max(0.0f, hann));
    }

    reset();
}

void NoiseSuppressor::set_level(NoiseSuppressionLevel level) noexcept
{
    if (level_ != level) {
        level_ = level;
        reset();
    }
}

void NoiseSuppressor::reset() noexcept
{
    z1_ = 0.0f;
    z2_ = 0.0f;
    in_buf_.fill(0.0f);
    in_fill_ = k_hop_size; // First hop pre-zeroed for clean overlap start
    ola_tail_.fill(0.0f);
    noise_psd_.fill(1e-7f);
    prev_post_gain_.fill(1.0f);
    prev_mag2_.fill(1e-7f);
    frames_seen_ = 0;
}

void NoiseSuppressor::process(std::span<const float> in, std::vector<float>& out)
{
    out.clear();
    if (in.empty()) { return; }

    if (level_ == NoiseSuppressionLevel::off) {
        out.assign(in.begin(), in.end());
        return;
    }

    out.reserve(in.size() + k_hop_size);

    // Stage 1: 85 Hz Butterworth HPF (applied sample-by-sample)
    if (level_ == NoiseSuppressionLevel::hpf_only) {
        for (float x : in) {
            const float sx = std::isfinite(x) ? x : 0.0f;
            const float y  = b0_ * sx + z1_;
            z1_            = b1_ * sx - a1_ * y + z2_;
            z2_            = b2_ * sx - a2_ * y;
            out.push_back(std::clamp(y, -1.0f, 1.0f));
        }
        return;
    }

    // Stage 1 + Stage 2: HPF -> 50% overlap-add STFT spectral Wiener denoiser
    for (float x : in) {
        const float sx = std::isfinite(x) ? x : 0.0f;
        const float y  = b0_ * sx + z1_;
        z1_            = b1_ * sx - a1_ * y + z2_;
        z2_            = b2_ * sx - a2_ * y;

        in_buf_[in_fill_++] = y;
        if (in_fill_ == k_fft_size) {
            process_fft_frame(out);
            std::copy(in_buf_.begin() + static_cast<std::ptrdiff_t>(k_hop_size), in_buf_.end(), in_buf_.begin());
            in_fill_ = k_hop_size;
        }
    }
}

void NoiseSuppressor::process_fft_frame(std::vector<float>& out)
{
    std::array<float, k_fft_size> re{};
    std::array<float, k_fft_size> im{};
    for (std::size_t i = 0; i < k_fft_size; ++i) {
        re[i] = in_buf_[i] * window_[i];
    }

    fft_256(re, im, false);

    const bool  strong       = (level_ == NoiseSuppressionLevel::strong);
    const float over_sub     = strong ? 1.85f : 1.15f;
    const float gain_floor   = strong ? 0.08f : 0.22f;
    const float dd_attack    = 0.50f; // Fast attack on speech onsets so initial consonants ("Ч", "Т", "К", "П") aren't crushed
    const float dd_release   = 0.94f; // Smooth release during steady/falling frames to prevent musical noise

    ++frames_seen_;
    const bool bootstrap = (frames_seen_ <= 8);

    std::array<float, k_bins> gains{};
    for (std::size_t k = 0; k < k_bins; ++k) {
        const float mag2 = re[k] * re[k] + im[k] * im[k];

        if (bootstrap) {
            // Fast initial noise floor calibration on the first ~64 ms
            if (frames_seen_ == 1) {
                noise_psd_[k] = std::max(mag2, 1e-8f);
            } else {
                noise_psd_[k] = 0.70f * noise_psd_[k] + 0.30f * std::max(mag2, 1e-8f);
            }
        } else {
            // Asymmetric noise tracker: drops quickly into valleys, rises very slowly when energy is near floor
            // and freezes during clear speech bursts (mag2 > 4x noise floor).
            const float ratio = mag2 / std::max(noise_psd_[k], 1e-9f);
            if (mag2 < noise_psd_[k]) {
                noise_psd_[k] = 0.88f * noise_psd_[k] + 0.12f * mag2;
            } else if (ratio < 2.2f) {
                noise_psd_[k] = 0.988f * noise_psd_[k] + 0.012f * mag2;
            } else if (ratio < 4.5f) {
                noise_psd_[k] = 0.997f * noise_psd_[k] + 0.003f * mag2;
            }
            noise_psd_[k] = std::max(noise_psd_[k], 1e-9f);
        }

        const float n_psd    = noise_psd_[k] * over_sub;
        const float post_snr = mag2 / std::max(n_psd, 1e-9f);
        const float prev_est = (prev_post_gain_[k] * prev_post_gain_[k] * prev_mag2_[k]) / std::max(n_psd, 1e-9f);
        const float dd_alpha = (post_snr > 2.5f && post_snr > prev_est * 1.5f) ? dd_attack : dd_release;
        const float prio_snr = dd_alpha * prev_est + (1.0f - dd_alpha) * std::max(post_snr - 1.0f, 0.0f);

        // Wiener gain with smooth floor
        float g = prio_snr / (prio_snr + 1.0f);
        g       = std::clamp(g, gain_floor, 1.0f);

        gains[k]          = g;
        prev_post_gain_[k] = g;
        prev_mag2_[k]      = mag2;
    }

    // Light 3-bin spectral smoothing across frequency bins to suppress isolated tonal artifacts
    for (std::size_t k = 1; k + 1 < k_bins; ++k) {
        const float gs = 0.2f * gains[k - 1] + 0.6f * gains[k] + 0.2f * gains[k + 1];
        re[k] *= gs;
        im[k] *= gs;
        // Mirror conjugate symmetry for real-valued inverse FFT
        const std::size_t mk = k_fft_size - k;
        re[mk] *= gs;
        im[mk] *= gs;
    }
    re[0] *= gains[0];
    im[0] *= gains[0];
    re[k_fft_size / 2] *= gains[k_fft_size / 2];
    im[k_fft_size / 2] *= gains[k_fft_size / 2];

    fft_256(re, im, true);

    // 50% overlap-add synthesis with sqrt-Hann window
    for (std::size_t i = 0; i < k_hop_size; ++i) {
        const float s = ola_tail_[i] + re[i] * window_[i];
        out.push_back(std::clamp(s, -1.0f, 1.0f));
        ola_tail_[i] = re[i + k_hop_size] * window_[i + k_hop_size];
    }
}

namespace {

struct Fft512Tables {
    static constexpr std::size_t N = StereoCenterFocus::k_fft_size;
    std::array<std::uint16_t, N>    bit_rev{};
    std::array<float, N / 2>        cos_fwd{};
    std::array<float, N / 2>        sin_fwd{};

    Fft512Tables() noexcept
    {
        for (std::size_t i = 0, j = 0; i < N; ++i) {
            bit_rev[i] = static_cast<std::uint16_t>(j);
            std::size_t bit = N >> 1;
            for (; j & bit; bit >>= 1) { j ^= bit; }
            j ^= bit;
        }
        for (std::size_t k = 0; k < N / 2; ++k) {
            const float angle = (-2.0f * std::numbers::pi_v<float>) * static_cast<float>(k) / static_cast<float>(N);
            cos_fwd[k]        = std::cos(angle);
            sin_fwd[k]        = std::sin(angle);
        }
    }
};

const Fft512Tables& fft512_tables() noexcept
{
    static const Fft512Tables tbl;
    return tbl;
}

void fft_512(std::array<float, StereoCenterFocus::k_fft_size>& re,
             std::array<float, StereoCenterFocus::k_fft_size>& im,
             bool inverse) noexcept
{
    constexpr std::size_t N   = StereoCenterFocus::k_fft_size;
    const auto&           tbl = fft512_tables();

    for (std::size_t i = 1; i < N; ++i) {
        const std::size_t j = tbl.bit_rev[i];
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }

    const float sin_sign = inverse ? -1.0f : 1.0f;
    for (std::size_t len = 2; len <= N; len <<= 1) {
        const std::size_t half = len >> 1;
        const std::size_t step = N / len;
        for (std::size_t i = 0; i < N; i += len) {
            for (std::size_t j = 0; j < half; ++j) {
                const std::size_t tw = j * step;
                const float       wr = tbl.cos_fwd[tw];
                const float       wi = tbl.sin_fwd[tw] * sin_sign;
                const std::size_t u  = i + j;
                const std::size_t v  = u + half;
                const float       vr = re[v] * wr - im[v] * wi;
                const float       vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
            }
        }
    }

    if (inverse) {
        constexpr float inv_n = 1.0f / static_cast<float>(N);
        for (std::size_t i = 0; i < N; ++i) {
            re[i] *= inv_n;
            im[i] *= inv_n;
        }
    }
}

} // namespace

StereoCenterFocus::StereoCenterFocus() noexcept
{
    for (std::size_t i = 0; i < k_fft_size; ++i) {
        const float hann = 0.5f * (1.0f - std::cos(2.0f * std::numbers::pi_v<float> * static_cast<float>(i) /
                                                   static_cast<float>(k_fft_size)));
        window_[i] = std::sqrt(std::max(0.0f, hann));
    }
    reset();
}

void StereoCenterFocus::set_level(int level) noexcept
{
    const int clamped = std::clamp(level, 0, 2);
    if (level_ != clamped) {
        level_ = clamped;
        reset();
    }
}

void StereoCenterFocus::reset() noexcept
{
    mid_buf_.fill(0.0f);
    side_buf_.fill(0.0f);
    in_fill_ = k_hop_size;
    ola_tail_.fill(0.0f);
    prev_gain_.fill(1.0f);
}

void StereoCenterFocus::process_stereo_to_mono(std::span<const float> interleaved,
                                               int                    channels,
                                               float                  gain,
                                               std::vector<float>&    mono_out)
{
    mono_out.clear();
    if (interleaved.empty() || channels <= 0) { return; }

    const std::size_t ch_u   = static_cast<std::size_t>(channels);
    const std::size_t frames = interleaved.size() / ch_u;
    if (frames == 0) { return; }

    if (level_ <= 0 || channels < 2) {
        mono_out.resize(frames);
        const float inv_ch = 1.0f / static_cast<float>(channels);
        for (std::size_t f = 0; f < frames; ++f) {
            float sum = 0.0f;
            for (std::size_t c = 0; c < ch_u; ++c) {
                const float v = interleaved[f * ch_u + c];
                sum += std::isfinite(v) ? v : 0.0f;
            }
            mono_out[f] = std::clamp(sum * inv_ch * gain, -1.0f, 1.0f);
        }
        return;
    }

    mono_out.reserve(frames + k_hop_size);
    for (std::size_t f = 0; f < frames; ++f) {
        const float raw_l = interleaved[f * ch_u];
        const float raw_r = interleaved[f * ch_u + 1u];
        const float l     = std::isfinite(raw_l) ? raw_l : 0.0f;
        const float r     = std::isfinite(raw_r) ? raw_r : 0.0f;

        mid_buf_[in_fill_]  = 0.5f * (l + r);
        side_buf_[in_fill_] = 0.5f * (l - r);
        ++in_fill_;

        if (in_fill_ == k_fft_size) {
            process_fft_frame(gain, mono_out);
            std::copy(mid_buf_.begin() + static_cast<std::ptrdiff_t>(k_hop_size), mid_buf_.end(), mid_buf_.begin());
            std::copy(side_buf_.begin() + static_cast<std::ptrdiff_t>(k_hop_size), side_buf_.end(), side_buf_.begin());
            in_fill_ = k_hop_size;
        }
    }
}

void StereoCenterFocus::process_fft_frame(float gain, std::vector<float>& mono_out)
{
    std::array<float, k_fft_size> m_re{};
    std::array<float, k_fft_size> m_im{};
    std::array<float, k_fft_size> s_re{};
    std::array<float, k_fft_size> s_im{};

    for (std::size_t i = 0; i < k_fft_size; ++i) {
        m_re[i] = mid_buf_[i] * window_[i];
        s_re[i] = side_buf_[i] * window_[i];
    }

    fft_512(m_re, m_im, false);
    fft_512(s_re, s_im, false);

    // Gentle: moderate ~10 dB off-axis suppression; Focused: tight ~16 dB forward cone.
    const bool  focused    = (level_ >= 2);
    const float side_beta  = focused ? 4.2f : 2.2f;
    const float gain_floor = focused ? 0.16f : 0.30f;

    std::array<float, k_bins> raw_g{};
    for (std::size_t k = 0; k < k_bins; ++k) {
        const float m2 = m_re[k] * m_re[k] + m_im[k] * m_im[k];
        const float s2 = s_re[k] * s_re[k] + s_im[k] * s_im[k];
        // Center coherence mask: 1.0 when L == R (s2 == 0), drops sharply as Side energy grows.
        const float ratio = m2 / (m2 + side_beta * s2 + 1e-10f);
        float       g     = focused ? (ratio * ratio) : std::pow(ratio, 1.35f);
        g                 = std::clamp(g, gain_floor, 1.0f);
        // Temporal smoothing (fast attack on centered voices, smooth release)
        const float alpha = (g > prev_gain_[k]) ? 0.50f : 0.28f;
        const float sm    = prev_gain_[k] + alpha * (g - prev_gain_[k]);
        prev_gain_[k]     = sm;
        raw_g[k]          = sm;
    }

    // Light 3-bin spectral smoothing to prevent watery musical artifacts
    for (std::size_t k = 1; k + 1 < k_bins; ++k) {
        const float gs = 0.20f * raw_g[k - 1] + 0.60f * raw_g[k] + 0.20f * raw_g[k + 1];
        m_re[k] *= gs;
        m_im[k] *= gs;
        const std::size_t mk = k_fft_size - k;
        m_re[mk] *= gs;
        m_im[mk] *= gs;
    }
    m_re[0] *= raw_g[0];
    m_im[0] *= raw_g[0];
    m_re[k_fft_size / 2] *= raw_g[k_fft_size / 2];
    m_im[k_fft_size / 2] *= raw_g[k_fft_size / 2];

    fft_512(m_re, m_im, true);

    for (std::size_t i = 0; i < k_hop_size; ++i) {
        const float s = (ola_tail_[i] + m_re[i] * window_[i]) * gain;
        mono_out.push_back(std::clamp(s, -1.0f, 1.0f));
        ola_tail_[i] = m_re[i + k_hop_size] * window_[i + k_hop_size];
    }
}

} // namespace vrctt::audio
