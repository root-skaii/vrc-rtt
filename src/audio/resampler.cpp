#include "audio/resampler.hpp"

#include <algorithm>
#include <cmath>

namespace vrctt::audio {

namespace {
constexpr double k_pi = 3.14159265358979323846;

// 0th-order modified Bessel function for Kaiser window.
double bessel_i0(double x) noexcept
{
    double sum  = 1.0;
    double term = 1.0;
    const double x2 = (x * x) * 0.25;
    for (int k = 1; k <= 20; ++k) {
        term *= x2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-12 * sum) { break; }
    }
    return sum;
}

double sinc(double x) noexcept
{
    if (std::abs(x) < 1e-9) { return 1.0; }
    const double px = k_pi * x;
    return std::sin(px) / px;
}

} // namespace

void HighPassFilter::configure(float sample_rate_hz, float cutoff_hz) noexcept
{
    if (sample_rate_hz <= 0.0f) { return; }
    const double w0    = 2.0 * k_pi * static_cast<double>(cutoff_hz) / static_cast<double>(sample_rate_hz);
    const double cosw0 = std::cos(w0);
    const double sinw0 = std::sin(w0);
    const double alpha = sinw0 / std::sqrt(2.0);
    const double a0    = 1.0 + alpha;

    b0_ = static_cast<float>(((1.0 + cosw0) * 0.5) / a0);
    b1_ = static_cast<float>(-(1.0 + cosw0) / a0);
    b2_ = b0_;
    a1_ = static_cast<float>((-2.0 * cosw0) / a0);
    a2_ = static_cast<float>((1.0 - alpha) / a0);
    reset();
}

void HighPassFilter::reset() noexcept
{
    z1_ = 0.0f;
    z2_ = 0.0f;
}

void HighPassFilter::process_inplace(std::span<float> samples) noexcept
{
    for (float& s : samples) {
        const float x = std::isfinite(s) ? s : 0.0f;
        const float y = b0_ * x + z1_;
        z1_           = b1_ * x - a1_ * y + z2_;
        z2_           = b2_ * x - a2_ * y;
        if (!std::isfinite(y) || !std::isfinite(z1_) || !std::isfinite(z2_)) {
            reset();
            s = 0.0f;
        } else {
            s = y;
        }
    }
}

void SincResampler::build_filter_table()
{
    const double     cutoff = std::min(1.0, static_cast<double>(dst_rate_) / static_cast<double>(src_rate_)) * 0.92;
    constexpr double beta   = 5.0;
    const double     inv_i0 = 1.0 / bessel_i0(beta);

    if (src_rate_ > dst_rate_ && (src_rate_ % dst_rate_) == 0) {
        int_decim_ = src_rate_ / dst_rate_;
        // Exact integer decimation (e.g. 48000 -> 16000 = 3:1): only phase 0 is needed!
        poly_table_.resize(static_cast<std::size_t>(k_taps));
        double wsum = 0.0;
        for (int idx = 0; idx < k_taps; ++idx) {
            const int    k = idx - k_half_taps + 1;
            const double d = static_cast<double>(k);
            const double n = d / static_cast<double>(k_half_taps);
            double       w = 0.0;
            if (std::abs(n) < 1.0) {
                const double win = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - n * n))) * inv_i0;
                w                = sinc(d * cutoff) * win * cutoff;
            }
            poly_table_[static_cast<std::size_t>(idx)] = static_cast<float>(w);
            wsum += w;
        }
        if (wsum > 1e-9) {
            const float inv = static_cast<float>(1.0 / wsum);
            for (float& c : poly_table_) { c *= inv; }
        }
        return;
    }

    int_decim_ = 0;
    // Precompute (k_phases + 1) rows so fractional positions can linearly interpolate between row p and p+1.
    poly_table_.resize(static_cast<std::size_t>((k_phases + 1) * k_taps));
    for (int p = 0; p <= k_phases; ++p) {
        const double frac = static_cast<double>(p) / static_cast<double>(k_phases);
        float*       row  = poly_table_.data() + static_cast<std::size_t>(p * k_taps);
        double       wsum = 0.0;
        for (int idx = 0; idx < k_taps; ++idx) {
            const int    k = idx - k_half_taps + 1;
            const double d = static_cast<double>(k) - frac;
            const double n = d / static_cast<double>(k_half_taps);
            double       w = 0.0;
            if (std::abs(n) < 1.0) {
                const double win = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - n * n))) * inv_i0;
                w                = sinc(d * cutoff) * win * cutoff;
            }
            row[idx] = static_cast<float>(w);
            wsum += w;
        }
        if (wsum > 1e-9) {
            const float inv = static_cast<float>(1.0 / wsum);
            for (int idx = 0; idx < k_taps; ++idx) { row[idx] *= inv; }
        }
    }
}

void SincResampler::configure(int src_rate_hz, int dst_rate_hz)
{
    src_rate_ = std::max(8000, src_rate_hz);
    dst_rate_ = std::max(8000, dst_rate_hz);
    step_     = static_cast<double>(src_rate_) / static_cast<double>(dst_rate_);
    build_filter_table();
    reset();
}

void SincResampler::reset() noexcept
{
    phase_ = 0.0;
    history_.assign(static_cast<std::size_t>(k_half_taps * 2), 0.0f);
}

void SincResampler::process(std::span<const float> in, std::vector<float>& out)
{
    if (in.empty()) { return; }
    if (src_rate_ == dst_rate_) {
        out.insert(out.end(), in.begin(), in.end());
        return;
    }
    if (poly_table_.empty()) { build_filter_table(); }

    history_.insert(history_.end(), in.begin(), in.end());

    const std::size_t est_out = static_cast<std::size_t>(static_cast<double>(in.size()) / step_) + 4u;
    out.reserve(out.size() + est_out);

    const int max_center_i = static_cast<int>(history_.size()) - k_half_taps - 1;
    if (int_decim_ > 0) {
        // Ultra-fast integer decimation path (e.g. 48 kHz -> 16 kHz): zero trig/Bessel per sample.
        int          center = static_cast<int>(std::llround(phase_)) + k_half_taps;
        const float* coeff  = poly_table_.data();
        const float* hist   = history_.data();
        while (center <= max_center_i) {
            const float* src = hist + (center - k_half_taps + 1);
            float        acc = 0.0f;
            for (int idx = 0; idx < k_taps; ++idx) {
                acc += src[idx] * coeff[idx];
            }
            out.push_back(std::clamp(acc, -1.0f, 1.0f));
            center += int_decim_;
        }
        const std::size_t consumed = (history_.size() > static_cast<std::size_t>(k_taps))
            ? history_.size() - static_cast<std::size_t>(k_taps)
            : 0;
        if (consumed > 0) {
            history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(consumed));
            center -= static_cast<int>(consumed);
        }
        phase_ = static_cast<double>(center - k_half_taps);
        return;
    }

    double       pos        = phase_ + static_cast<double>(k_half_taps);
    const double max_center = static_cast<double>(max_center_i);
    const float* hist       = history_.data();
    const float* tbl        = poly_table_.data();

    while (pos <= max_center) {
        const int    center = static_cast<int>(std::floor(pos));
        const double frac   = pos - static_cast<double>(center);
        const double fphase = frac * static_cast<double>(k_phases);
        const int    p0     = std::clamp(static_cast<int>(fphase), 0, k_phases - 1);
        const float  alpha  = static_cast<float>(fphase - static_cast<double>(p0));
        const float  om_a   = 1.0f - alpha;

        const float* row0 = tbl + static_cast<std::size_t>(p0 * k_taps);
        const float* row1 = row0 + k_taps;
        const float* src  = hist + (center - k_half_taps + 1);

        float acc = 0.0f;
        for (int idx = 0; idx < k_taps; ++idx) {
            acc += src[idx] * (row0[idx] * om_a + row1[idx] * alpha);
        }
        out.push_back(std::clamp(acc, -1.0f, 1.0f));
        pos += step_;
    }

    const std::size_t consumed = (history_.size() > static_cast<std::size_t>(k_taps))
        ? history_.size() - static_cast<std::size_t>(k_taps)
        : 0;
    if (consumed > 0) {
        history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(consumed));
        pos -= static_cast<double>(consumed);
    }
    phase_ = pos - static_cast<double>(k_half_taps);
}

LevelMetrics measure_levels(std::span<const float> samples) noexcept
{
    if (samples.empty()) { return {}; }
    double sq   = 0.0;
    float  peak = 0.0f;
    for (float s : samples) {
        const float a = std::abs(s);
        if (a > peak) { peak = a; }
        sq += static_cast<double>(s) * static_cast<double>(s);
    }
    return {
        .rms  = static_cast<float>(std::sqrt(sq / static_cast<double>(samples.size()))),
        .peak = peak,
    };
}

void StreamingAgc::configure(float target_rms, float max_gain) noexcept
{
    target_rms_ = std::clamp(target_rms, 0.02f, 0.25f);
    max_gain_   = std::clamp(max_gain, 1.0f, 24.0f);
    reset();
}

void StreamingAgc::reset() noexcept
{
    noise_floor_  = 0.0025f;
    gain_         = 1.0f;
    hold_frames_  = 0;
    bootstrapped_ = false;
}

void StreamingAgc::process_inplace(std::span<float> samples_16k) noexcept
{
    if (samples_16k.empty()) { return; }

    constexpr std::size_t k_frame      = 320;    // 20 ms @ 16 kHz
    constexpr float       k_min_signal = 0.00045f; // ~ -67 dBFS (digital silence / quantization floor)
    constexpr float       k_knee       = 0.78f;
    constexpr float       k_headroom   = 0.19f;  // soft ceiling <= 0.97

    for (std::size_t pos = 0; pos < samples_16k.size(); pos += k_frame) {
        const std::size_t  n  = std::min(k_frame, samples_16k.size() - pos);
        const LevelMetrics fm = measure_levels(samples_16k.subspan(pos, n));

        // 1. Asymmetric ambient noise-floor tracker:
        //    - Drops promptly into quiet pauses so quiet speakers aren't masked by an earlier loud speaker.
        //    - Rises very slowly when energy is near floor (steady hum / low BGM) and freezes on speech bursts.
        if (!bootstrapped_) {
            if (fm.rms > 1e-5f) {
                noise_floor_  = std::clamp(fm.rms, 0.0003f, 0.03f);
                bootstrapped_ = true;
            }
        } else if (fm.rms > 1e-5f) {
            const float ratio = fm.rms / std::max(noise_floor_, 0.00025f);
            if (fm.rms < noise_floor_) {
                noise_floor_ = 0.90f * noise_floor_ + 0.10f * fm.rms;
            } else if (ratio < 1.85f) {
                noise_floor_ = 0.994f * noise_floor_ + 0.006f * fm.rms;
            } else if (ratio < 2.6f) {
                noise_floor_ = 0.9985f * noise_floor_ + 0.0015f * fm.rms;
            }
            noise_floor_ = std::clamp(noise_floor_, 0.00025f, 0.05f);
        }

        // 2. SNR-gated gain target:
        //    Only boost frames clearly standing above the ambient floor (prevents amplifying steady room hiss or BGM!).
        const float snr = fm.rms / std::max(noise_floor_, 0.00025f);
        float       desired = 1.0f;
        float       alpha   = 0.06f;

        if (fm.rms >= k_min_signal && snr >= 2.25f) {
            // Cap boost so ambient floor is never pushed above ~0.018 RMS (~ -35 dBFS).
            const float floor_safe_cap = std::clamp(0.018f / std::max(noise_floor_, 0.00025f), 1.0f, max_gain_);
            const float eff_max_gain   = std::min(max_gain_, floor_safe_cap);
            desired                    = std::clamp(target_rms_ / fm.rms, 0.65f, eff_max_gain);
            // Fast pull-down if a loud avatar speaks; responsive smooth pull-up for quiet voices.
            alpha       = (desired < gain_) ? 0.55f : 0.24f;
            hold_frames_ = 14; // Hold gain ~280 ms across inter-syllable micro-pauses
        } else if (fm.rms > target_rms_ * 1.4f) {
            // Sudden loud transient / shout even before floor settles -> immediately attenuate safely.
            desired = std::clamp(target_rms_ / fm.rms, 0.55f, 1.0f);
            alpha   = 0.60f;
        } else if (hold_frames_ > 0) {
            --hold_frames_;
            desired = gain_; // Keep steady gain across brief consonant/breath dips
            alpha   = 0.0f;
        } else {
            // Idle silence or steady non-speech floor -> smoothly relax back to unity (1.0x)
            desired = 1.0f;
            alpha   = 0.05f;
        }

        const float prev_gain = gain_;
        gain_                 = gain_ + alpha * (desired - gain_);

        const float inv_n = 1.0f / static_cast<float>(n);
        for (std::size_t i = 0; i < n; ++i) {
            const float g = prev_gain + (gain_ - prev_gain) * (static_cast<float>(i) * inv_n);
            const float x = std::isfinite(samples_16k[pos + i]) ? samples_16k[pos + i] : 0.0f;
            float       y = x * g;
            const float a = std::abs(y);
            if (a > k_knee) {
                const float compressed = k_knee + k_headroom * std::tanh((a - k_knee) / k_headroom);
                y                      = (y < 0.0f) ? -compressed : compressed;
            }
            samples_16k[pos + i] = std::clamp(y, -0.98f, 0.98f);
        }
    }
}

void normalize_utterance(std::span<float> samples, float target_rms, float max_gain) noexcept
{
    if (samples.empty()) { return; }
    const LevelMetrics overall = measure_levels(samples);
    if (overall.rms < 1e-4f) { return; }

    // Per-frame dynamic range compressor (AGC) + soft knee limiter:
    // lifts fading/distant VRChat voices smoothly toward `target_rms` without letting a single
    // loud mic pop/laugh pin the entire sentence down, and without boosting silent dropout gaps.
    constexpr std::size_t k_frame    = 320; // 20 ms @ 16 kHz
    const float           noise_gate = std::clamp(overall.rms * 0.30f, 0.00045f, 0.0045f);
    constexpr float       k_knee     = 0.78f;
    constexpr float       k_headroom = 0.19f; // soft ceiling <= 0.97

    // Seed initial gain from overall active level (clamped conservatively) so the very first syllable is balanced.
    float env_gain = std::clamp(target_rms / std::max(overall.rms, noise_gate), 0.65f, std::min(max_gain, 5.0f));

    for (std::size_t pos = 0; pos < samples.size(); pos += k_frame) {
        const std::size_t n = std::min(k_frame, samples.size() - pos);
        const LevelMetrics fm = measure_levels(samples.subspan(pos, n));

        float desired = 1.0f;
        if (fm.rms > noise_gate) {
            desired = std::clamp(target_rms / fm.rms, 0.45f, max_gain);
        } else {
            // Silent gap or internet packet-loss dropout: relax toward unity so background hiss isn't amplified.
            desired = 1.0f;
        }

        const float prev_gain = env_gain;
        const float alpha     = (desired < env_gain) ? 0.55f : 0.25f;
        env_gain              = env_gain + alpha * (desired - env_gain);

        const float inv_n = 1.0f / static_cast<float>(n);
        for (std::size_t i = 0; i < n; ++i) {
            const float g = prev_gain + (env_gain - prev_gain) * (static_cast<float>(i) * inv_n);
            const float x = std::isfinite(samples[pos + i]) ? samples[pos + i] : 0.0f;
            float       y = x * g;
            const float a = std::abs(y);
            if (a > k_knee) {
                const float compressed = k_knee + k_headroom * std::tanh((a - k_knee) / k_headroom);
                y                      = (y < 0.0f) ? -compressed : compressed;
            }
            samples[pos + i] = std::clamp(y, -0.98f, 0.98f);
        }
    }
}

} // namespace vrctt::audio
