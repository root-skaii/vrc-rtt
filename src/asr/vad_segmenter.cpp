#include "asr/vad_segmenter.hpp"

#include "audio/resampler.hpp"

#include <algorithm>
#include <cmath>

namespace vrctt::asr {

void VadSegmenter::configure(const VadParams& params, VadCallbacks callbacks)
{
    params_ = params;
    cb_     = std::move(callbacks);
    reset();
}

void VadSegmenter::reset()
{
    pending_.clear();
    pre_roll_.clear();
    utterance_.clear();
    in_speech_        = false;
    active_windows_   = 0;
    silence_windows_  = 0;
    since_partial_ms_ = 0;
    bad_vad_windows_  = 0;
    last_prob_        = 0.0f;
    if (cb_.reset_vad_state) { cb_.reset_vad_state(); }
}

void VadSegmenter::push_samples(std::span<const float> samples_16k)
{
    if (samples_16k.empty()) { return; }
    pending_.reserve(pending_.size() + samples_16k.size());
    for (float s : samples_16k) {
        pending_.push_back(std::isfinite(s) ? s : 0.0f);
    }

    // Process every 2 windows (64 ms) so crisp 1-syllable words ("Да", "はい", "对") trigger VAD promptly.
    const std::size_t min_batch = static_cast<std::size_t>(k_window_size * 2);
    if (pending_.size() >= min_batch) {
        process_batch();
    }
}

void VadSegmenter::flush()
{
    if (!pending_.empty()) {
        // Pad any partial trailing window (< 32 ms) with zeros so a crisp word spoken right before
        // pressing Mute is still evaluated by Silero VAD instead of being silently dropped.
        const std::size_t rem = pending_.size() % static_cast<std::size_t>(k_window_size);
        if (rem != 0) {
            pending_.resize(pending_.size() + (static_cast<std::size_t>(k_window_size) - rem), 0.0f);
        }
        process_batch();
    }
    if (in_speech_ && !utterance_.empty()) {
        finalize_utterance(false);
    } else {
        // Clear stale pre-roll/pending buffers on explicit mute-flush so old audio never leaks into the next unmute.
        pre_roll_.clear();
        active_windows_  = 0;
        silence_windows_ = 0;
        if (cb_.reset_vad_state) { cb_.reset_vad_state(); }
    }
    pending_.clear();
}

void VadSegmenter::process_batch()
{
    const std::size_t n_wins = pending_.size() / static_cast<std::size_t>(k_window_size);
    if (n_wins == 0) { return; }
    const std::size_t n_samples = n_wins * static_cast<std::size_t>(k_window_size);
    const std::span<const float> batch{pending_.data(), n_samples};

    probs_scratch_.clear();
    if (cb_.evaluate_probs) {
        cb_.evaluate_probs(batch, probs_scratch_);
    }

    for (std::size_t i = 0; i < n_wins; ++i) {
        const std::span<const float> win = batch.subspan(i * k_window_size, k_window_size);
        float prob = 0.0f;
        if (i < probs_scratch_.size() && std::isfinite(probs_scratch_[i])) {
            prob             = std::clamp(probs_scratch_[i], 0.0f, 1.0f);
            bad_vad_windows_ = 0;
        } else {
            if (i < probs_scratch_.size() && ++bad_vad_windows_ >= 4) {
                bad_vad_windows_ = 0;
                if (cb_.reset_vad_state) { cb_.reset_vad_state(); }
            }
            // Energy fallback when neural VAD model is unavailable or produced non-finite output.
            const auto lv = audio::measure_levels(win);
            prob          = std::clamp((lv.rms - 0.008f) * 28.0f, 0.0f, 1.0f);
        }
        last_prob_ = prob;
        process_window(win, prob);
    }

    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(n_samples));
}

void VadSegmenter::process_window(std::span<const float> win, float prob)
{
    const std::size_t max_pre_roll = static_cast<std::size_t>(
        std::max(1, params_.pre_roll_ms) * (k_sample_rate / 1000));
    const int min_speech_wins = std::max(1, (params_.min_speech_ms + k_window_ms - 1) / k_window_ms);
    const int min_sil_wins    = std::max(1, (params_.min_silence_ms + k_window_ms - 1) / k_window_ms);
    const int max_speech_wins = std::max(10, params_.max_speech_ms / k_window_ms);
    const int soft_split_wins = (params_.soft_split_ms > 0 && params_.soft_split_ms < params_.max_speech_ms)
        ? (params_.soft_split_ms / k_window_ms)
        : max_speech_wins;
    const int soft_sil_wins   = std::max(2, (params_.soft_silence_ms + k_window_ms - 1) / k_window_ms);

    const float enter_th = params_.threshold;
    const float stay_th  = std::max(0.10f, params_.threshold - 0.14f); // Hysteresis prevents choppy cuts
    const bool  speech   = in_speech_ ? (prob >= stay_th) : (prob >= enter_th);

    if (!in_speech_) {
        pre_roll_.insert(pre_roll_.end(), win.begin(), win.end());
        if (pre_roll_.size() > max_pre_roll) {
            pre_roll_.erase(pre_roll_.begin(),
                            pre_roll_.begin() + static_cast<std::ptrdiff_t>(pre_roll_.size() - max_pre_roll));
        }

        if (speech) {
            ++active_windows_;
            if (active_windows_ >= 2) {
                in_speech_        = true;
                silence_windows_  = 0;
                since_partial_ms_ = 0;
                utterance_        = pre_roll_;
                pre_roll_.clear();
                if (cb_.on_speech_start) { cb_.on_speech_start(); }
            }
        } else {
            active_windows_ = 0;
        }
        return;
    }

    // Currently inside active speech.
    utterance_.insert(utterance_.end(), win.begin(), win.end());
    ++active_windows_;
    since_partial_ms_ += k_window_ms;

    if (speech) {
        silence_windows_ = 0;
    } else {
        ++silence_windows_;
    }

    // Adaptive short-utterance endpointing: crisp 1-2 word replies ("Да!", "はい!", "OK") end cleanly
    // without needing the full mid-sentence thinking pause, shaving ~120-180 ms off perceived RTT.
    int eff_sil_wins = min_sil_wins;
    if (params_.adaptive_endpoint && params_.min_silence_ms > 220) {
        const int active_speech_wins = active_windows_ - silence_windows_;
        if (active_speech_wins >= min_speech_wins && active_speech_wins <= (1800 / k_window_ms)) {
            const int short_sil_ms = std::min(params_.min_silence_ms, std::max(220, (params_.min_silence_ms * 7) / 10));
            eff_sil_wins           = std::max(1, (short_sil_ms + k_window_ms - 1) / k_window_ms);
        }
    }

    // Nonstop speaker clause split: once continuous speech exceeds `soft_split_ms` (e.g. 5.5s),
    // split cleanly on the very next brief breath (`soft_silence_ms`, ~160ms) instead of waiting for hard cut.
    const bool soft_breath_cut = (active_windows_ >= soft_split_wins) && (silence_windows_ >= soft_sil_wins);

    if (silence_windows_ >= eff_sil_wins || soft_breath_cut) {
        if (active_windows_ >= min_speech_wins) {
            finalize_utterance(false);
        } else {
            utterance_.clear();
            in_speech_       = false;
            active_windows_  = 0;
            silence_windows_ = 0;
            if (cb_.reset_vad_state) { cb_.reset_vad_state(); }
        }
        return;
    }

    if (active_windows_ >= max_speech_wins) {
        finalize_utterance(true);
        return;
    }

    if (params_.emit_partials && cb_.on_partial_audio && since_partial_ms_ >= params_.partial_interval_ms &&
        utterance_.size() >= static_cast<std::size_t>(k_sample_rate / 2)) {
        since_partial_ms_ = 0;
        cb_.on_partial_audio(utterance_);
    }
}

void VadSegmenter::finalize_utterance(bool valley_split)
{
    std::vector<float> tail_carry;
    if (valley_split && utterance_.size() > static_cast<std::size_t>(k_sample_rate * 2)) {
        // Search the last 1.2s for the lowest-energy 32ms window to avoid slicing mid-syllable.
        const std::size_t search_span = static_cast<std::size_t>(k_sample_rate * 12 / 10);
        const std::size_t start_idx   = utterance_.size() - std::min(search_span, utterance_.size());
        std::size_t       best_cut    = utterance_.size();
        float             best_rms    = 1e9f;
        for (std::size_t i = start_idx; i + k_window_size <= utterance_.size(); i += k_window_size) {
            const float r = audio::measure_levels({utterance_.data() + i, k_window_size}).rms;
            if (r < best_rms) {
                best_rms = r;
                best_cut = i;
            }
        }
        if (best_cut < utterance_.size() && best_cut > static_cast<std::size_t>(k_sample_rate)) {
            tail_carry.assign(utterance_.begin() + static_cast<std::ptrdiff_t>(best_cut), utterance_.end());
            utterance_.resize(best_cut);
        }
    }

    if (!utterance_.empty()) {
        audio::normalize_utterance(utterance_, 0.11f, 10.0f);
        // Pad 120 ms of leading silence and 200 ms of trailing silence so Whisper / Qwen3-ASR's mel STFT
        // never clips the first consonant right after unmuting or the final syllable right before muting.
        constexpr std::size_t k_lead_pad  = static_cast<std::size_t>(k_sample_rate * 12 / 100);
        constexpr std::size_t k_trail_pad = static_cast<std::size_t>(k_sample_rate / 5);
        std::vector<float>    padded;
        padded.reserve(k_lead_pad + utterance_.size() + k_trail_pad);
        padded.assign(k_lead_pad, 0.0f);
        padded.insert(padded.end(), utterance_.begin(), utterance_.end());
        padded.resize(padded.size() + k_trail_pad, 0.0f);
        if (cb_.on_utterance_complete) { cb_.on_utterance_complete(std::move(padded)); }
    }

    utterance_.clear();
    silence_windows_  = 0;
    since_partial_ms_ = 0;

    if (!tail_carry.empty()) {
        utterance_      = std::move(tail_carry);
        in_speech_      = true;
        active_windows_ = static_cast<int>(utterance_.size() / k_window_size);
    } else {
        in_speech_      = false;
        active_windows_ = 0;
        if (cb_.reset_vad_state) { cb_.reset_vad_state(); }
    }
}

} // namespace vrctt::asr
