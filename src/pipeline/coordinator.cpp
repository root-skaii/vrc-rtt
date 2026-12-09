#include "pipeline/coordinator.hpp"

#include "asr/hallucination_filter.hpp"
#include "audio/resampler.hpp"
#include "core/http_client.hpp"
#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"
#include "translate/prompt_builder.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <format>

namespace vrctt::pipeline {

namespace {

bool is_latin_language(std::string_view code) noexcept
{
    return code == "en" || code == "de" || code == "fr" || code == "es";
}

bool is_already_target_language(std::string_view utf8, std::string_view my_lang, std::string_view tgt_lang) noexcept
{
    if (utf8.empty() || my_lang == tgt_lang) { return false; }

    const unsigned mask       = asr::detect_utf8_scripts(utf8);
    const bool     has_cyrillic = (mask & asr::script_cyrillic) != 0u;
    const bool     has_kana     = (mask & asr::script_kana) != 0u;
    const bool     has_han      = (mask & asr::script_han) != 0u;
    const bool     has_hangul   = (mask & asr::script_hangul) != 0u;
    const bool     has_latin    = (mask & asr::script_latin) != 0u;

    const bool my_is_latin = is_latin_language(my_lang);
    const bool my_is_zh    = (my_lang == "zh" || my_lang == "zh-tw");
    const bool tgt_is_zh   = (tgt_lang == "zh" || tgt_lang == "zh-tw");
    if (tgt_lang == "ja") {
        if (my_is_zh) {
            return has_kana && !has_cyrillic && !has_hangul;
        }
        return (has_kana || has_han) && !has_cyrillic && !has_hangul && (!my_is_latin || !has_latin);
    }
    if (tgt_lang == "ru") {
        return has_cyrillic && !has_kana && !has_hangul && (!my_is_zh || !has_han) &&
               (!my_is_latin || !has_latin);
    }
    if (tgt_lang == "ko") {
        return has_hangul && !has_cyrillic && !has_kana && (!my_is_zh || !has_han) &&
               (!my_is_latin || !has_latin);
    }
    if (tgt_is_zh && !my_is_zh) {
        return has_han && !has_kana && !has_cyrillic && !has_hangul && (!my_is_latin || !has_latin);
    }
    if (is_latin_language(tgt_lang) && !my_is_latin) {
        return has_latin && !has_cyrillic && !has_kana && !has_han && !has_hangul;
    }
    return false;
}

void push_metric_ring(std::vector<float>& ring, float v, std::size_t cap = 64)
{
    if (ring.size() >= cap) { ring.erase(ring.begin()); }
    ring.push_back(v);
}

bool chord_held_global(const strata::key_chord& c) noexcept
{
    if (!c.bound()) { return false; }
    const int vk = static_cast<int>(c.key);
    if ((::GetAsyncKeyState(vk) & 0x8000) == 0) { return false; }
    if (c.ctrl && (::GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0) { return false; }
    if (c.shift && (::GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0) { return false; }
    if (c.alt && (::GetAsyncKeyState(VK_MENU) & 0x8000) == 0) { return false; }
    return true;
}

std::int64_t steady_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string build_models_endpoint(std::string_view base_url)
{
    std::string base{core::text::trim(base_url)};
    while (!base.empty() && base.back() == '/') { base.pop_back(); }
    constexpr std::string_view k_chat_suffix = "/chat/completions";
    if (base.ends_with(k_chat_suffix)) {
        base.erase(base.size() - k_chat_suffix.size());
    }
    if (base.ends_with("/models")) { return base; }
    return base + "/models";
}

} // namespace

void apply_echo_guard(std::span<float> probs,
                      bool             peer_active,
                      float            mic_rms,
                      float            peer_rms,
                      float            boost) noexcept
{
    if (!peer_active || boost <= 0.0f) { return; }
    // Barge-in: if user's microphone is clearly louder than peer playback, let them talk over VRChat audio.
    if (mic_rms >= peer_rms * 1.45f && mic_rms >= 0.015f) { return; }
    for (float& p : probs) {
        p = std::max(0.0f, p - boost);
    }
}

std::string build_rolling_asr_prompt(std::string_view base_hint,
                                     std::string_view recent_text,
                                     std::size_t      max_recent_chars)
{
    const std::string_view base = core::text::trim(base_hint);
    const std::string      clean_recent = core::text::sanitize_utf8(core::text::trim(recent_text));
    if (clean_recent.empty() || max_recent_chars == 0) {
        return std::string{base};
    }

    // Keep the last `max_recent_chars` UTF-8 codepoints (advancing past any partial leading word if trimmed).
    const std::size_t total_chars = core::text::utf8_char_count(clean_recent);
    std::string_view  tail{clean_recent};
    if (total_chars > max_recent_chars) {
        const std::size_t skip = total_chars - max_recent_chars;
        std::size_t       pos  = 0;
        std::size_t       seen = 0;
        while (pos < tail.size() && seen < skip) {
            const auto b = static_cast<unsigned char>(tail[pos]);
            std::size_t len = 1;
            if ((b & 0xe0u) == 0xc0u) { len = 2; }
            else if ((b & 0xf0u) == 0xe0u) { len = 3; }
            else if ((b & 0xf8u) == 0xf0u) { len = 4; }
            pos = std::min(tail.size(), pos + len);
            ++seen;
        }
        tail = tail.substr(pos);
        // For space-delimited scripts, advance past any split leading word.
        if (const std::size_t sp = tail.find(' '); sp != std::string_view::npos && sp < 20) {
            tail = core::text::trim(tail.substr(sp + 1));
        }
    }
    if (tail.empty()) { return std::string{base}; }
    if (base.empty()) { return std::string{tail}; }
    return std::format("{} {}", base, tail);
}

AsrEnqueueOutcome enqueue_bounded_asr_job(std::deque<AsrJob>& queue,
                                          AsrJob              job,
                                          std::size_t         max_partials,
                                          std::size_t         max_finals)
{
    if (job.is_partial) {
        if (queue.size() >= max_partials) {
            return AsrEnqueueOutcome::dropped_partial_busy;
        }
        queue.push_back(std::move(job));
        return AsrEnqueueOutcome::queued;
    }

    std::erase_if(queue, [](const AsrJob& j) { return j.is_partial; });
    bool overflow = false;
    while (queue.size() >= max_finals) {
        queue.pop_front();
        overflow = true;
    }
    queue.push_back(std::move(job));
    return overflow ? AsrEnqueueOutcome::dropped_oldest_final : AsrEnqueueOutcome::queued;
}

Coordinator::Coordinator(core::Settings& settings, core::EnvConfig& env, core::Glossary& glossary, core::ModelManager& models)
    : settings_{settings}, env_{env}, glossary_{glossary}, models_{models}, sys_{core::probe_system_info()}, router_{models_},
      peer_auto_detect_lang_{settings_.peer_auto_detect_lang}
{
    snap_.my_language     = settings_.my_language;
    snap_.target_language = settings_.target_language;
    tts_.set_on_update([this] { push_wake(); });
    tts_.set_peer_busy_callback([this] {
        if (peer_speaking_atomic_.load(std::memory_order_acquire)) { return true; }
        const std::int64_t last_ms = last_peer_voice_ms_.load(std::memory_order_acquire);
        return last_ms > 0 && (steady_now_ms() - last_ms) < 450;
    });
    core::log::info("SYS", "{} | ProcLoopback={} | {} threads (AVX2={}) | RAM {} MB | GPU: {} ({} MB, Vulkan={}) | Tier: {}",
                    sys_.os_version, sys_.supports_process_loopback ? "yes" : "no",
                    sys_.cpu_threads, sys_.has_avx2 ? "yes" : "no",
                    sys_.ram_total_mb, sys_.gpu_name, sys_.gpu_vram_mb,
                    sys_.has_vulkan ? "yes" : "no", core::tier_label(sys_.recommended_tier));
}

Coordinator::~Coordinator()
{
    stop();
}

void Coordinator::push_wake()
{
    std::function<void()> cb;
    {
        const std::lock_guard lock{state_mu_};
        cb = wake_ui_;
    }
    if (cb) { cb(); }
}

void Coordinator::start(std::function<void()> wake_ui)
{
    {
        const std::lock_guard lock{state_mu_};
        wake_ui_ = std::move(wake_ui);
    }

    stop_req_.store(false, std::memory_order_release);
    session_.start_new_session(core::paths::sessions_dir(), settings_.save_session_jsonl);
    recorder_.set_on_update([this] { push_wake(); });
    apply_recorder_settings();

    mic_asr_.thread     = std::jthread{[this] { asr_worker_loop(true); }};
    peer_asr_.thread    = std::jthread{[this] { asr_worker_loop(false); }};
    outgoing_tx_.thread = std::jthread{[this] { translate_lane_loop(true); }};
    incoming_tx_.thread = std::jthread{[this] { translate_lane_loop(false); }};
    asr_loader_thread_  = std::jthread{[this] { asr_loader_loop(); }};
    reload_asr_models();
    apply_audio_and_osc_settings();
    if (settings_.primary_provider == core::TranslatorProvider::local_llm) {
        prewarm_local_llm_async();
    }
}

void Coordinator::stop()
{
    stop_req_.store(true, std::memory_order_release);
    mic_cap_.stop();
    peer_cap_.stop();
    recorder_.stop();
    osc_.stop();
    tts_.stop();
    mic_asr_.cv.notify_all();
    peer_asr_.cv.notify_all();
    outgoing_tx_.cv.notify_all();
    incoming_tx_.cv.notify_all();
    reload_cv_.notify_all();
    if (asr_loader_thread_.joinable()) { asr_loader_thread_.join(); }
    if (mic_asr_.thread.joinable()) { mic_asr_.thread.join(); }
    if (peer_asr_.thread.joinable()) { peer_asr_.thread.join(); }
    if (outgoing_tx_.thread.joinable()) { outgoing_tx_.thread.join(); }
    if (incoming_tx_.thread.joinable()) { incoming_tx_.thread.join(); }

    std::vector<TranslateWorker> remaining_workers;
    {
        const std::lock_guard lock{workers_mu_};
        remaining_workers.swap(translate_workers_);
    }
    remaining_workers.clear();

    {
        const std::lock_guard lock{mic_vad_mu_};
        if (mic_vad_model_) { mic_vad_model_->unload(); }
        if (mic_ten_vad_) { mic_ten_vad_->unload(); }
    }
    {
        const std::lock_guard lock{peer_vad_mu_};
        if (peer_vad_model_) { peer_vad_model_->unload(); }
        if (peer_ten_vad_) { peer_ten_vad_->unload(); }
    }
    mic_gtcrn_.unload();
    peer_dpdfnet_.unload();
    peer_ced_tagger_.unload();
    whisper_.unload_model();
    peer_whisper_.unload_model();
    qwen_asr_.unload_model();
    mic_sherpa_.unload_model();
    peer_sherpa_.unload_model();
    router_.stop_local();
}

void Coordinator::reload_asr_models(bool force_vad)
{
    {
        const std::lock_guard lock{state_mu_};
        snap_.my_language     = settings_.my_language;
        snap_.target_language = settings_.target_language;
    }
    {
        const std::lock_guard lock{reload_mu_};
        pending_force_vad_     = pending_force_vad_ || force_vad;
        pending_vad_id_        = settings_.active_vad_id;
        pending_mic_asr_id_    = settings_.active_whisper_id;
        pending_peer_asr_id_   = settings_.effective_peer_asr_id();
        pending_mic_lang_        = settings_.my_language;
        pending_peer_lang_       = settings_.target_language;
        pending_peer_auto_detect_ = settings_.peer_auto_detect_lang;
        pending_use_gpu_         = settings_.whisper_use_gpu;
        pending_gpu_device_    = settings_.whisper_gpu_device;
        pending_cpu_threads_   = settings_.local_llm_threads;
        pending_low_priority_    = settings_.low_priority_ai;
        pending_reserve_cores_   = settings_.reserve_vrchat_cores;
        pending_gtcrn_enabled_   = settings_.gtcrn_mic_denoiser;
        pending_mic_vad_thresh_  = settings_.vad_threshold;
        pending_peer_vad_thresh_ = settings_.peer_vad_threshold;
        reload_pending_          = true;
        asr_reload_busy_.store(true, std::memory_order_release);
    }
    reload_cv_.notify_all();
    push_wake();
}

void Coordinator::asr_loader_loop()
{
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (!stop_req_.load(std::memory_order_acquire)) {
        std::string vad_id;
        bool        force_vad     = false;
        std::string mic_id;
        std::string peer_id;
        std::string mic_lang;
        std::string peer_lang;
        bool        peer_auto_detect = false;
        bool        use_gpu          = true;
        int         gpu_device    = -1;
        int         cpu_threads   = 4;
        bool        low_priority    = true;
        bool        reserve_cores   = true;
        bool        gtcrn_enabled   = false;
        float       mic_vad_thresh  = 0.45f;
        float       peer_vad_thresh = 0.45f;
        {
            std::unique_lock lock{reload_mu_};
            reload_cv_.wait(lock, [&] { return stop_req_.load(std::memory_order_acquire) || reload_pending_; });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            vad_id             = pending_vad_id_;
            force_vad          = pending_force_vad_;
            mic_id             = pending_mic_asr_id_;
            peer_id            = pending_peer_asr_id_;
            mic_lang           = pending_mic_lang_;
            peer_lang          = pending_peer_lang_;
            peer_auto_detect   = pending_peer_auto_detect_;
            use_gpu            = pending_use_gpu_;
            gpu_device         = pending_gpu_device_;
            cpu_threads        = pending_cpu_threads_;
            low_priority       = pending_low_priority_;
            reserve_cores      = pending_reserve_cores_;
            gtcrn_enabled      = pending_gtcrn_enabled_;
            mic_vad_thresh     = pending_mic_vad_thresh_;
            peer_vad_thresh    = pending_peer_vad_thresh_;
            pending_force_vad_ = false;
            reload_pending_    = false;
            asr_reload_busy_.store(true, std::memory_order_release);
        }
        push_wake();
        reload_asr_models_impl(vad_id, force_vad, mic_id, peer_id, mic_lang, peer_lang, peer_auto_detect,
                               use_gpu, gpu_device, cpu_threads, low_priority, reserve_cores,
                               gtcrn_enabled, mic_vad_thresh, peer_vad_thresh);
        {
            const std::lock_guard lock{reload_mu_};
            if (!reload_pending_) {
                asr_reload_busy_.store(false, std::memory_order_release);
            }
        }
        reload_cv_.notify_all();
        push_wake();
    }
}

void Coordinator::reload_asr_models_impl(const std::string& vad_id,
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
                                         float              peer_vad_thresh)
{
    const std::lock_guard exec_lock{asr_reload_exec_mu_};
    std::string           dll_err;
    if (!whisper_.ensure_dll_loaded(&dll_err)) {
        const std::lock_guard lock{state_mu_};
        snap_.last_error = dll_err;
        core::log::warn("ASR", "{}", dll_err);
    }

    // Load VAD (TEN VAD via Sherpa-ONNX when selected & runnable, else Silero VAD v6).
    const std::string sherpa_dll = models_.sherpa_dll_path();
    const bool        want_ten   = (vad_id == "ten-vad") && models_.is_installed("ten-vad") && !sherpa_dll.empty();
    const std::string eff_vad_id = want_ten ? std::string{"ten-vad"} : std::string{"silero-vad-v6"};
    const std::string vad_path   = models_.path_for_id(eff_vad_id);
    bool              vad_already_ready = false;
    {
        const std::lock_guard mlock{mic_vad_mu_};
        const std::lock_guard plock{peer_vad_mu_};
        const bool silero_ok = mic_vad_model_ && mic_vad_model_->is_loaded() &&
                               peer_vad_model_ && peer_vad_model_->is_loaded();
        const bool ten_ok    = mic_ten_vad_ && mic_ten_vad_->is_loaded() &&
                               peer_ten_vad_ && peer_ten_vad_->is_loaded();
        vad_already_ready = !force_vad &&
                            !vad_path.empty() &&
                            loaded_vad_path_ == vad_path &&
                            (want_ten ? ten_ok : silero_ok);
    }
    if (!vad_already_ready) {
        bool loaded_ten = false;
        if (want_ten) {
            auto next_mic  = std::make_unique<asr::SherpaTenVadInstance>();
            auto next_peer = std::make_unique<asr::SherpaTenVadInstance>();
            const bool ok_m = next_mic->load(sherpa_dll, vad_path, mic_vad_thresh, 1);
            const bool ok_p = next_peer->load(sherpa_dll, vad_path, peer_vad_thresh, 1);
            if (ok_m && ok_p) {
                std::unique_ptr<asr::SileroVadInstance>    old_sil_m, old_sil_p;
                std::unique_ptr<asr::SherpaTenVadInstance> old_ten_m, old_ten_p;
                {
                    const std::lock_guard lock{mic_vad_mu_};
                    old_sil_m    = std::move(mic_vad_model_);
                    old_ten_m    = std::move(mic_ten_vad_);
                    mic_ten_vad_ = std::move(next_mic);
                    mic_seg_.reset();
                }
                {
                    const std::lock_guard lock{peer_vad_mu_};
                    old_sil_p     = std::move(peer_vad_model_);
                    old_ten_p     = std::move(peer_ten_vad_);
                    peer_ten_vad_ = std::move(next_peer);
                    peer_seg_.reset();
                }
                loaded_vad_path_ = vad_path;
                loaded_ten       = true;
            } else {
                core::log::warn("VAD", "TEN VAD failed to initialize; falling back to Silero VAD");
            }
        }
        if (!loaded_ten) {
            const std::string sil_path = models_.path_for_id("silero-vad-v6");
            if (!sil_path.empty() && models_.is_installed("silero-vad-v6")) {
                auto next_mic  = whisper_.create_vad();
                auto next_peer = whisper_.create_vad();
                if (next_mic) { (void)next_mic->load(sil_path, 1); }
                if (next_peer) { (void)next_peer->load(sil_path, 1); }
                std::unique_ptr<asr::SileroVadInstance>    old_mic, old_peer;
                std::unique_ptr<asr::SherpaTenVadInstance> old_ten_m, old_ten_p;
                {
                    const std::lock_guard lock{mic_vad_mu_};
                    old_ten_m      = std::move(mic_ten_vad_);
                    old_mic        = std::move(mic_vad_model_);
                    mic_vad_model_ = std::move(next_mic);
                    mic_seg_.reset();
                }
                {
                    const std::lock_guard lock{peer_vad_mu_};
                    old_ten_p       = std::move(peer_ten_vad_);
                    old_peer        = std::move(peer_vad_model_);
                    peer_vad_model_ = std::move(next_peer);
                    peer_seg_.reset();
                }
                loaded_vad_path_ = sil_path;
            } else {
                loaded_vad_path_.clear();
                core::log::warn("VAD", "Neural VAD model not downloaded yet (using energy fallback until installed)");
            }
        }
    }

    // Load optional GTCRN neural speech denoiser when installed & enabled (1 thread is empirically faster than 2).
    const std::string gtcrn_path = models_.path_for_id("gtcrn-denoiser");
    if (gtcrn_enabled && !sherpa_dll.empty() && models_.is_installed("gtcrn-denoiser")) {
        if (!mic_gtcrn_.is_loaded() || mic_gtcrn_.loaded_model_path() != gtcrn_path) {
            (void)mic_gtcrn_.load(sherpa_dll, gtcrn_path, 1);
        }
    } else if (mic_gtcrn_.is_loaded()) {
        mic_gtcrn_.unload();
    }

    // Load optional DPDFNet Baseline (12 dB cap) for adaptive guitar/music/noise enhancement on VRChat peer audio.
    const bool        want_dpdfnet = (settings_.peer_dpdfnet_enabled || settings_.peer_ced_tagger_enabled);
    const std::string dpdf_path    = models_.path_for_id("dpdfnet-baseline");
    if (want_dpdfnet && !sherpa_dll.empty() && models_.is_installed("dpdfnet-baseline")) {
        if (!peer_dpdfnet_.is_loaded() || peer_dpdfnet_.loaded_model_path() != dpdf_path) {
            (void)peer_dpdfnet_.load_dpdfnet(sherpa_dll, dpdf_path, 12.0f, 1);
        }
    } else if (peer_dpdfnet_.is_loaded()) {
        peer_dpdfnet_.unload();
    }

    // Load optional CED-Mini Audio Scene Tagger (~30 ms CPU) for smart clean-speech bypass / music-DPDFNet routing.
    const std::string ced_path   = models_.path_for_id("ced-mini-tagger");
    const std::string ced_labels = models_.extra_path_for_id("ced-mini-tagger");
    if (settings_.peer_ced_tagger_enabled && !sherpa_dll.empty() && models_.is_installed("ced-mini-tagger")) {
        if (!peer_ced_tagger_.is_loaded() || peer_ced_tagger_.loaded_model_path() != ced_path) {
            (void)peer_ced_tagger_.load(sherpa_dll, ced_path, ced_labels, 1);
        }
    } else if (peer_ced_tagger_.is_loaded()) {
        peer_ced_tagger_.unload();
    }

    if (stop_req_.load(std::memory_order_acquire)) { return; }

    const std::string eff_peer_id       = peer_asr_id.empty() ? mic_asr_id : peer_asr_id;
    const std::string eff_peer_asr_lang = peer_auto_detect ? std::string{"auto"} : peer_lang;
    const bool        mic_qwen          = mic_asr_id.starts_with("qwen3-asr-");
    const bool        peer_qwen         = eff_peer_id.starts_with("qwen3-asr-");
    const bool        mic_sherpa        = mic_asr_id.starts_with("sherpa-");
    const bool        peer_sherpa       = eff_peer_id.starts_with("sherpa-");
    const bool        share_w           = (!mic_qwen && !peer_qwen && !mic_sherpa && !peer_sherpa && mic_asr_id == eff_peer_id);
    const bool        same_sherpa_lang  =
        (asr::classify_sherpa_asr_id(mic_asr_id) != asr::SherpaAsrKind::sense_voice) ||
        (asr::normalize_sensevoice_lang(mic_lang) == asr::normalize_sensevoice_lang(eff_peer_asr_lang));
    const bool        share_s           = (mic_sherpa && peer_sherpa && mic_asr_id == eff_peer_id && same_sherpa_lang);

    mic_uses_qwen_.store(mic_qwen, std::memory_order_release);
    peer_uses_qwen_.store(peer_qwen, std::memory_order_release);
    mic_uses_sherpa_.store(mic_sherpa, std::memory_order_release);
    peer_uses_sherpa_.store(peer_sherpa, std::memory_order_release);
    peer_shares_mic_whisper_.store(share_w, std::memory_order_release);
    peer_shares_mic_sherpa_.store(share_s, std::memory_order_release);

    std::string last_err;

    const std::string qid   = mic_qwen ? mic_asr_id : (peer_qwen ? eff_peer_id : std::string{});
    const std::string qpath = qid.empty() ? std::string{} : models_.path_for_id(qid);
    const std::string wpath = (mic_qwen || mic_sherpa) ? std::string{} : models_.path_for_id(mic_asr_id);
    const std::string ppath = (peer_qwen || peer_sherpa || share_w) ? std::string{} : models_.path_for_id(eff_peer_id);
    const std::string spath_mic  = mic_sherpa ? models_.path_for_id(mic_asr_id) : std::string{};
    const std::string spath_peer = (peer_sherpa && !share_s) ? models_.path_for_id(eff_peer_id) : std::string{};

    // 1. Unload any unused or changing engines first so VRAM/RAM is freed before loading the new model(s).
    if (!mic_qwen && !peer_qwen) {
        qwen_asr_.unload_model();
    } else if (qwen_asr_.is_model_loaded() && qwen_asr_.loaded_model_path() != qpath) {
        qwen_asr_.unload_model();
    }
    if (mic_qwen || mic_sherpa) {
        whisper_.abort_partial();
        whisper_.unload_model();
    }
    if (peer_qwen || peer_sherpa || share_w) {
        peer_whisper_.abort_partial();
        peer_whisper_.unload_model();
    }
    if (!mic_sherpa) {
        mic_sherpa_.unload_model();
    }
    if (!peer_sherpa || share_s) {
        peer_sherpa_.unload_model();
    }

    // 2. Load Mic Whisper/Parakeet or Sherpa-ONNX first so the user's microphone comes online immediately.
    if (mic_sherpa) {
        if (!spath_mic.empty() && models_.is_asr_runnable(mic_asr_id)) {
            std::string err;
            if (!mic_sherpa_.load_model(sherpa_dll, spath_mic, mic_asr_id,
                                        std::clamp(cpu_threads, 1, 4), &err, mic_lang)) {
                last_err = err;
            }
        } else {
            mic_sherpa_.unload_model();
            core::log::warn("ASR", "Active Mic Sherpa-ONNX model ({}) or runtime not installed yet", mic_asr_id);
        }
        reload_cv_.notify_all();
    } else if (!mic_qwen) {
        if (!wpath.empty() && models_.is_installed(mic_asr_id)) {
            if (whisper_.loaded_model_path() != wpath) { whisper_.abort_partial(); }
            std::string err;
            if (!whisper_.load_model(wpath, use_gpu, &err, mic_lang, gpu_device)) { last_err = err; }
        } else {
            whisper_.abort_partial();
            whisper_.unload_model();
            core::log::warn("ASR", "Active Mic S2T model ({}) not installed yet - download it in Models tab", mic_asr_id);
        }
        whisper_.clear_abort_partial();
        reload_cv_.notify_all();
    }

    if (stop_req_.load(std::memory_order_acquire)) { return; }

    // 3. Load Qwen3-ASR if either (or both) stream uses it.
    if (mic_qwen || peer_qwen) {
        const std::string mmpath = models_.extra_path_for_id(qid);
        if (!qpath.empty() && !mmpath.empty() && models_.is_installed(qid)) {
            std::string err;
            if (!qwen_asr_.load_model(models_.llama_server_exe_path(), qpath, mmpath, use_gpu, 18792, &err,
                                      cpu_threads, gpu_device, low_priority, reserve_cores)) {
                last_err = err;
            }
        } else {
            qwen_asr_.unload_model();
            core::log::warn("ASR", "Active Qwen3-ASR model ({}) not installed yet - download it in Models tab", qid);
        }
        reload_cv_.notify_all();
    }

    if (stop_req_.load(std::memory_order_acquire)) { return; }

    // 4. Load dedicated VRChat Peer Whisper/Kotoba or Sherpa-ONNX engine if different from Mic.
    if (peer_sherpa && !share_s) {
        if (!spath_peer.empty() && models_.is_asr_runnable(eff_peer_id)) {
            std::string err;
            if (!peer_sherpa_.load_model(sherpa_dll, spath_peer, eff_peer_id,
                                         std::clamp(cpu_threads, 1, 4), &err, eff_peer_asr_lang)) {
                last_err = err;
            }
        } else {
            peer_sherpa_.unload_model();
            core::log::warn("ASR", "Active VRChat Sherpa-ONNX model ({}) or runtime not installed yet", eff_peer_id);
        }
        reload_cv_.notify_all();
    } else if (!peer_qwen && !peer_sherpa && !share_w) {
        if (!ppath.empty() && models_.is_installed(eff_peer_id)) {
            if (peer_whisper_.loaded_model_path() != ppath) { peer_whisper_.abort_partial(); }
            std::string err;
            if (!peer_whisper_.load_model(ppath, use_gpu, &err, peer_lang, gpu_device)) { last_err = err; }
        } else {
            peer_whisper_.abort_partial();
            peer_whisper_.unload_model();
            core::log::warn("ASR", "Active VRChat S2T model ({}) not installed yet - download it in Models tab", eff_peer_id);
        }
        peer_whisper_.clear_abort_partial();
        reload_cv_.notify_all();
    }

    {
        const std::lock_guard lock{state_mu_};
        snap_.last_error = last_err;
    }
}

void Coordinator::prewarm_local_llm_async()
{
    if (stop_req_.load(std::memory_order_acquire)) { return; }
    if (!models_.is_installed(settings_.active_local_llm_id)) { return; }
    if (!models_.is_installed("llama-runtime-vulkan") &&
        !models_.is_installed("llama-runtime-cuda") &&
        !models_.is_installed("llama-runtime-cuda13") &&
        !models_.is_installed("llama-runtime-cpu")) {
        return;
    }
    if (prewarm_busy_.exchange(true, std::memory_order_acq_rel)) { return; }

    const core::Settings s_copy = settings_;
    spawn_translate_worker([this, s_copy] {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::string err;
        if (router_.prewarm_local(s_copy, &err)) {
            core::log::info("LLM", "Pre-warmed local llama-server ({})", s_copy.active_local_llm_id);
        } else if (!err.empty()) {
            core::log::debug("LLM", "Local LLM pre-warm skipped: {}", err);
        }
        prewarm_busy_.store(false, std::memory_order_release);
        push_wake();
    });
}

void Coordinator::reload_env(std::string* status_msg)
{
    env_ = core::load_env(env_.env_path);
    core::log::info("ENV", "Reloaded .env from {} (DashScope={}, OpenCode={}, DeepL={})",
                    env_.env_path,
                    core::mask_secret(env_.dashscope_api_key),
                    core::mask_secret(env_.opencode_api_key),
                    core::mask_secret(env_.deepl_api_key));
    if (status_msg) {
        *status_msg = std::format("Reloaded .env (DashScope: {} · OpenCode: {} · DeepL: {})",
                                  core::mask_secret(env_.dashscope_api_key),
                                  core::mask_secret(env_.opencode_api_key),
                                  core::mask_secret(env_.deepl_api_key));
    }
    push_wake();
}

void Coordinator::configure_tts()
{
    const int prov = std::clamp(settings_.tts_provider, 0, 4);
    const int dir  = std::clamp(settings_.tts_direction, 0, 2);

    const std::string primary_tts_lang = (dir == 1) ? settings_.target_language : settings_.my_language;
    std::string       resolved_tts_id  = models_.resolve_tts_model(primary_tts_lang, settings_.tts_sherpa_model_id);
    if (!models_.is_tts_runnable(resolved_tts_id) && dir == 2) {
        const std::string alt_id = models_.resolve_tts_model(settings_.target_language, settings_.tts_sherpa_model_id);
        if (models_.is_tts_runnable(alt_id)) {
            resolved_tts_id = alt_id;
        }
    }

    audio::TtsConfig tcfg{};
    tcfg.provider              = static_cast<audio::TtsProvider>(prov);
    tcfg.direction             = static_cast<audio::TtsDirectionMode>(dir);
    tcfg.voice                 = settings_.tts_voice;
    tcfg.base_url              = settings_.tts_openai_url;
    tcfg.voicevox_url          = settings_.tts_voicevox_url;
    tcfg.model                 = settings_.tts_openai_model;
    tcfg.api_key               = env_.openai_compat_api_key;
    tcfg.output_device_name    = settings_.tts_output_device;
    tcfg.volume                  = settings_.tts_volume;
    tcfg.speed                   = settings_.tts_speed;
    tcfg.voicevox_intonation     = settings_.tts_voicevox_intonation;
    tcfg.voicevox_pitch          = settings_.tts_voicevox_pitch;
    tcfg.voicevox_pause_scale    = settings_.tts_voicevox_pause_scale;
    tcfg.voicevox_tempo_dynamics = settings_.tts_voicevox_tempo_dynamics;
    tcfg.voicevox_upspeak        = settings_.tts_voicevox_upspeak;
    tcfg.wait_for_peer_silence   = settings_.tts_wait_for_peer_silence;

    tcfg.sherpa_dll_path      = models_.sherpa_dll_path();
    tcfg.sherpa_model_id      = resolved_tts_id;
    tcfg.sherpa_model_dir     = (!resolved_tts_id.empty() && models_.is_installed(resolved_tts_id))
                                    ? models_.path_for_id(resolved_tts_id)
                                    : std::string{};
    tcfg.sherpa_threads       = std::clamp(settings_.tts_sherpa_threads, 1, 8);
    tcfg.sherpa_flow_steps    = std::clamp(settings_.tts_sherpa_steps, 2, 16);
    tcfg.sherpa_silence_scale = std::clamp(settings_.tts_sherpa_silence_scale, 0.0f, 1.0f);
    tcfg.ref_audio_path       = settings_.tts_ref_audio_path;
    tcfg.ref_text             = settings_.tts_ref_text;
    tcfg.low_priority         = settings_.low_priority_ai;
    tcfg.reserve_vrchat_cores = settings_.reserve_vrchat_cores;

    tcfg.sidecar_enabled                   = settings_.tts_sidecar_enabled;
    tcfg.sidecar_opts.executable           = settings_.tts_sidecar_exe;
    tcfg.sidecar_opts.args                 = settings_.tts_sidecar_args;
    tcfg.sidecar_opts.health_url           = settings_.tts_sidecar_health_url;
    tcfg.sidecar_opts.low_priority         = settings_.low_priority_ai;
    tcfg.sidecar_opts.reserve_vrchat_cores = settings_.reserve_vrchat_cores;
    if (tcfg.sidecar_opts.health_url.empty() && (prov == 2 || prov == 3)) {
        tcfg.sidecar_opts.health_url = audio::build_tts_health_url(
            prov == 2 ? settings_.tts_voicevox_url : settings_.tts_openai_url, prov);
    }

    const std::string tts_dev_lo = core::text::to_lower_ascii(settings_.tts_output_device);
    const bool        tts_is_vac =
        tts_dev_lo.find("virtual audio cable") != std::string::npos ||
        tts_dev_lo.find("cable input") != std::string::npos ||
        tts_dev_lo.find("vb-audio") != std::string::npos ||
        (tts_dev_lo.find("voicemeeter") != std::string::npos && tts_dev_lo.find("input") != std::string::npos);
    tts_echo_guard_.store(!tts_is_vac, std::memory_order_release);

    const std::string running_sc_health = tts_.active_sidecar_health_url();
    const std::string active_endpoint   = (prov == 2) ? settings_.tts_voicevox_url
                                        : (prov == 3) ? settings_.tts_openai_url
                                                      : std::string{};
    const bool sidecar_still_valid =
        (prov == 2 || prov == 3) &&
        settings_.tts_sidecar_enabled &&
        audio::tts_sidecar_matches_endpoint(running_sc_health, tcfg.sidecar_opts.health_url) &&
        audio::tts_sidecar_matches_endpoint(running_sc_health, active_endpoint);

    tts_.configure(std::move(tcfg));
    if ((tts_.is_sidecar_running() || tts_.is_sidecar_starting()) && !sidecar_still_valid && !running_sc_health.empty()) {
        spawn_translate_worker([this, stale = running_sc_health] {
            tts_.stop_sidecar_if_matching(stale);
            push_wake();
        });
    }
    if (prov != 0) {
        tts_.start();
    } else {
        tts_.cancel_all();
        if (tts_.is_local_model_loaded()) {
            spawn_translate_worker([this] {
                tts_.unload_local_model();
                push_wake();
            });
        }
    }
}

void Coordinator::sync_language_and_tts()
{
    {
        const std::lock_guard lock{state_mu_};
        snap_.my_language     = settings_.my_language;
        snap_.target_language = settings_.target_language;
    }
    configure_tts();
    push_wake();
}

void Coordinator::apply_audio_and_osc_settings()
{
    {
        const std::lock_guard lock{state_mu_};
        snap_.my_language     = settings_.my_language;
        snap_.target_language = settings_.target_language;
    }
    const bool prev_auto = peer_auto_detect_lang_.exchange(settings_.peer_auto_detect_lang, std::memory_order_acq_rel);
    if (prev_auto != settings_.peer_auto_detect_lang &&
        asr::classify_sherpa_asr_id(settings_.effective_peer_asr_id()) == asr::SherpaAsrKind::sense_voice) {
        reload_asr_models(false);
    }

    asr::VadParams mic_vp{};
    mic_vp.threshold           = settings_.vad_threshold;
    mic_vp.min_speech_ms       = settings_.vad_min_speech_ms;
    mic_vp.min_silence_ms      = settings_.vad_min_silence_ms;
    mic_vp.soft_split_ms       = 5500;
    mic_vp.soft_silence_ms     = 160;
    mic_vp.max_speech_ms       = settings_.vad_max_speech_ms;
    mic_vp.pre_roll_ms         = 350;
    mic_vp.partial_interval_ms = (settings_.perf_profile == 2) ? 450 : 750;
    mic_vp.emit_partials       = settings_.live_partial_preview;
    mic_vp.adaptive_endpoint   = settings_.adaptive_endpoint;

    asr::VadParams peer_vp = mic_vp;
    peer_vp.threshold      = settings_.peer_vad_threshold;
    peer_vp.min_silence_ms = settings_.peer_vad_min_silence_ms;
    peer_vp.soft_split_ms  = 4600; // Split crowded group chatter cleanly on brief breaths before 9.5s hard cut
    peer_vp.soft_silence_ms = 160;

    const bool  echo_guard_on = settings_.echo_guard_enabled;
    const float echo_boost    = std::clamp(settings_.echo_guard_boost, 0.0f, 0.6f);
    const std::string tts_dev_lo = core::text::to_lower_ascii(settings_.tts_output_device);
    const bool  tts_is_virtual_cable =
        tts_dev_lo.find("virtual audio cable") != std::string::npos ||
        tts_dev_lo.find("cable input") != std::string::npos ||
        tts_dev_lo.find("vb-audio") != std::string::npos ||
        (tts_dev_lo.find("voicemeeter") != std::string::npos && tts_dev_lo.find("input") != std::string::npos);
    tts_echo_guard_.store(!tts_is_virtual_cable, std::memory_order_release);

    {
        const std::lock_guard lock{mic_vad_mu_};
        mic_ns_.set_level(static_cast<audio::NoiseSuppressionLevel>(
            std::clamp(settings_.mic_noise_suppression, 0, 3)));
        mic_seg_.configure(mic_vp, {
            .evaluate_probs = [this, echo_guard_on, echo_boost](std::span<const float> s, std::vector<float>& probs) {
                if (mic_ten_vad_ && mic_ten_vad_->is_loaded()) {
                    (void)mic_ten_vad_->evaluate(s, probs);
                } else if (mic_vad_model_ && mic_vad_model_->is_loaded()) {
                    (void)mic_vad_model_->evaluate(s, probs);
                } else if (echo_guard_on) {
                    const std::size_t n_wins = s.size() / static_cast<std::size_t>(asr::VadSegmenter::k_window_size);
                    probs.reserve(n_wins);
                    for (std::size_t i = 0; i < n_wins; ++i) {
                        const auto lv = audio::measure_levels(s.subspan(
                            i * static_cast<std::size_t>(asr::VadSegmenter::k_window_size),
                            static_cast<std::size_t>(asr::VadSegmenter::k_window_size)));
                        probs.push_back(std::clamp((lv.rms - 0.008f) * 28.0f, 0.0f, 1.0f));
                    }
                }
                if (echo_guard_on && !probs.empty()) {
                    const std::int64_t now_ms     = steady_now_ms();
                    const std::int64_t last_ms    = last_peer_voice_ms_.load(std::memory_order_acquire);
                    const std::int64_t last_tts   = tts_.last_spoken_ms();
                    // Only engage TTS Echo Guard when TTS plays through physical speakers (never when routed to a Virtual Audio Cable).
                    const bool         tts_active = tts_echo_guard_.load(std::memory_order_acquire) &&
                                                    (tts_.is_speaking() ||
                                                     (last_tts > 0 && (now_ms - last_tts) <= 800));
                    const bool peer_active = peer_speaking_atomic_.load(std::memory_order_acquire) ||
                                             (last_ms > 0 && (now_ms - last_ms) <= 1000) ||
                                             tts_active;
                    const float ref_rms = tts_active
                        ? std::max(last_peer_rms_.load(std::memory_order_relaxed), 0.08f)
                        : last_peer_rms_.load(std::memory_order_relaxed);
                    apply_echo_guard(probs,
                                     peer_active,
                                     last_mic_rms_.load(std::memory_order_relaxed),
                                     ref_rms,
                                     echo_boost);
                }
                if (recorder_.active_mic_tap() && !probs.empty()) {
                    const float mrms = last_mic_rms_.load(std::memory_order_relaxed);
                    const bool  msp  = mic_seg_.is_speaking();
                    for (float pr : probs) {
                        recorder_.record_vad_frame(true, mrms, pr, msp);
                    }
                }
            },
            .reset_vad_state = [this] {
                if (mic_ten_vad_) { mic_ten_vad_->reset_state(); }
                if (mic_vad_model_) { mic_vad_model_->reset_state(); }
            },
            .on_speech_start = [this] {
                if (settings_.osc_enabled && settings_.osc_typing_indicator) { osc_.set_typing(true); }
                if (recorder_.active_mic_tap()) {
                    recorder_.record_event({0, "vad_start", "mic", {}, {}, {}, 0.0});
                }
                push_wake();
            },
            .on_partial_audio = [this](std::span<const float> s) {
                enqueue_asr({core::UtteranceDirection::outgoing_ru_to_ja, {s.begin(), s.end()}, true});
            },
            .on_utterance_complete = [this](std::vector<float> s) {
                if (settings_.osc_enabled && settings_.osc_typing_indicator) { osc_.set_typing(true); }
                enqueue_asr({core::UtteranceDirection::outgoing_ru_to_ja, std::move(s), false});
            },
        });
    }
    {
        const std::lock_guard lock{peer_vad_mu_};
        peer_ns_.set_level(static_cast<audio::NoiseSuppressionLevel>(
            std::clamp(settings_.peer_noise_suppression, 0, 3)));
        peer_agc_.configure(0.095f, 10.0f);
        peer_speaking_atomic_.store(false, std::memory_order_release);
        peer_seg_.configure(peer_vp, {
            .evaluate_probs = [this](std::span<const float> s, std::vector<float>& probs) {
                if (peer_ten_vad_ && peer_ten_vad_->is_loaded()) {
                    (void)peer_ten_vad_->evaluate(s, probs);
                } else if (peer_vad_model_ && peer_vad_model_->is_loaded()) {
                    (void)peer_vad_model_->evaluate(s, probs);
                }
                if (recorder_.active_peer_tap() && !probs.empty()) {
                    const float prms = last_peer_rms_.load(std::memory_order_relaxed);
                    const bool  psp  = peer_seg_.is_speaking();
                    for (float pr : probs) {
                        recorder_.record_vad_frame(false, prms, pr, psp);
                    }
                }
            },
            .reset_vad_state = [this] {
                if (peer_ten_vad_) { peer_ten_vad_->reset_state(); }
                if (peer_vad_model_) { peer_vad_model_->reset_state(); }
            },
            .on_speech_start = [this] {
                peer_speaking_atomic_.store(true, std::memory_order_release);
                last_peer_voice_ms_.store(steady_now_ms(), std::memory_order_release);
                if (recorder_.active_peer_tap()) {
                    recorder_.record_event({0, "vad_start", "peer", {}, {}, {}, 0.0});
                }
                push_wake();
            },
            .on_partial_audio = [this](std::span<const float> s) {
                enqueue_asr({core::UtteranceDirection::incoming_ja_to_ru, {s.begin(), s.end()}, true});
            },
            .on_utterance_complete = [this](std::vector<float> s) {
                last_peer_voice_ms_.store(steady_now_ms(), std::memory_order_release);
                enqueue_asr({core::UtteranceDirection::incoming_ja_to_ru, std::move(s), false});
            },
        });
    }

    osc_.set_auto_clear_seconds(settings_.osc_auto_clear_sec);
    osc_.configure(settings_.osc_host, settings_.osc_send_port, settings_.osc_recv_port,
                   settings_.sync_vrchat_mute,
                   [this](bool muted) {
                       if (vrchat_muted_.exchange(muted, std::memory_order_acq_rel) != muted) {
                           core::log::info("OSC", "VRChat MuteSelf -> {}", muted ? "MUTED" : "UNMUTED");
                           push_wake();
                       }
                   },
                   settings_.osc_query_enabled);

    configure_tts();

    mic_cap_.stop();
    if (settings_.mic_enabled) {
        audio::CaptureConfig mc{};
        mc.kind      = audio::CaptureKind::microphone;
        mc.device_id = settings_.mic_device_id;
        mc.gain      = settings_.mic_gain;
        mic_cap_.start(mc, [this](std::span<const float> samples, float rms) {
            bool muted_now = false;
            if (settings_.sync_vrchat_mute && vrchat_muted_.load(std::memory_order_acquire)) { muted_now = true; }
            if (settings_.mic_mode == core::MicCaptureMode::push_to_talk && !ptt_down_.load(std::memory_order_acquire)) {
                muted_now = true;
            } else if (settings_.mic_mode == core::MicCaptureMode::push_to_mute && ptt_down_.load(std::memory_order_acquire)) {
                muted_now = true;
            }

            const std::lock_guard lock{mic_vad_mu_};
            const float prev_rms = last_mic_rms_.load(std::memory_order_relaxed);
            float eff_rms = muted_now ? 0.0f : rms;
            if (!muted_now) {
                mic_ns_.process(samples, mic_ns_buf_);
                if (!mic_ns_buf_.empty()) {
                    if (mic_ns_.level() != audio::NoiseSuppressionLevel::off) {
                        eff_rms = audio::measure_levels(mic_ns_buf_).rms;
                    }
                    last_mic_rms_.store(eff_rms, std::memory_order_relaxed);
                    mic_seg_.push_samples(mic_ns_buf_);
                }
            } else {
                last_mic_rms_.store(0.0f, std::memory_order_relaxed);
                if (mic_seg_.has_buffered_audio()) { mic_seg_.flush(); }
            }
            // Throttle RMS-only UI wakes to ~16 Hz and skip waking while silent so D3D11/DWM stays idle during VRChat.
            const std::int64_t now_ms  = steady_now_ms();
            const std::int64_t last_wk = last_mic_rms_wake_ms_.load(std::memory_order_relaxed);
            if ((eff_rms >= 0.002f || prev_rms >= 0.002f) && (now_ms - last_wk >= 60)) {
                last_mic_rms_wake_ms_.store(now_ms, std::memory_order_relaxed);
                push_wake();
            }
        },
        [this](std::span<const float> raw, int sr, int ch) {
            bool muted_now = false;
            if (settings_.sync_vrchat_mute && vrchat_muted_.load(std::memory_order_acquire)) { muted_now = true; }
            if (settings_.mic_mode == core::MicCaptureMode::push_to_talk && !ptt_down_.load(std::memory_order_acquire)) {
                muted_now = true;
            } else if (settings_.mic_mode == core::MicCaptureMode::push_to_mute && ptt_down_.load(std::memory_order_acquire)) {
                muted_now = true;
            }
            recorder_.push_raw_mic(raw, sr, ch, muted_now);
        });
        mic_cap_.set_raw_tap_enabled(recorder_.active_mic_tap());
    } else {
        last_mic_rms_.store(0.0f, std::memory_order_relaxed);
        push_wake();
    }

    peer_cap_.stop();
    if (settings_.peer_enabled) {
        audio::CaptureConfig pc{};
        pc.kind = (settings_.prefer_vrchat_process_loopback && sys_.supports_process_loopback)
            ? audio::CaptureKind::vrchat_process_loopback
            : audio::CaptureKind::device_loopback;
        pc.device_id                   = settings_.speaker_device_id;
        pc.target_process_name         = settings_.target_process_name;
        pc.fallback_to_device_loopback = settings_.allow_speaker_fallback;
        pc.gain                        = settings_.peer_gain;
        peer_cap_.start(pc, [this](std::span<const float> samples, float rms) {
            const std::lock_guard lock{peer_vad_mu_};
            const float prev_rms = last_peer_rms_.load(std::memory_order_relaxed);
            peer_ns_.process(samples, peer_ns_buf_);
            if (settings_.peer_auto_gain && !peer_ns_buf_.empty()) {
                peer_agc_.process_inplace(peer_ns_buf_);
            }
            const float eff_rms = ((peer_ns_.level() != audio::NoiseSuppressionLevel::off || settings_.peer_auto_gain) &&
                                   !peer_ns_buf_.empty())
                ? audio::measure_levels(peer_ns_buf_).rms
                : rms;
            last_peer_rms_.store(eff_rms, std::memory_order_relaxed);
            if (!peer_ns_buf_.empty()) {
                peer_seg_.push_samples(peer_ns_buf_);
            }
            const bool speaking = peer_seg_.is_speaking();
            peer_speaking_atomic_.store(speaking, std::memory_order_release);
            const std::int64_t now_ms = steady_now_ms();
            if (speaking) {
                last_peer_voice_ms_.store(now_ms, std::memory_order_release);
            }
            const std::int64_t last_wk = last_peer_rms_wake_ms_.load(std::memory_order_relaxed);
            if ((eff_rms >= 0.002f || prev_rms >= 0.002f) && (now_ms - last_wk >= 60)) {
                last_peer_rms_wake_ms_.store(now_ms, std::memory_order_relaxed);
                push_wake();
            }
        },
        [this](std::span<const float> raw, int sr, int ch) {
            recorder_.push_raw_peer(raw, sr, ch);
        });
        peer_cap_.set_raw_tap_enabled(recorder_.active_peer_tap());
        peer_cap_.set_center_focus_level(settings_.peer_center_focus);
    } else {
        last_peer_rms_.store(0.0f, std::memory_order_relaxed);
        peer_speaking_atomic_.store(false, std::memory_order_release);
        push_wake();
    }
}

void Coordinator::poll_global_hotkeys()
{
    const bool down = chord_held_global(settings_.ptt_chord);
    if (ptt_down_.exchange(down, std::memory_order_acq_rel) != down) {
        push_wake();
    }

    if (settings_.tts_passthrough_hotkey_enabled && settings_.tts_passthrough_chord.bound()) {
        const bool pass_down = chord_held_global(settings_.tts_passthrough_chord);
        if (pass_down && !tts_passthrough_prev_) {
            toggle_tts_passthrough();
        }
        tts_passthrough_prev_ = pass_down;
    } else {
        tts_passthrough_prev_ = false;
    }

    if (settings_.recorder_ring_enabled && settings_.recorder_clip_hotkey_enabled &&
        settings_.recorder_clip_chord.bound()) {
        const bool clip_down = chord_held_global(settings_.recorder_clip_chord);
        if (clip_down && !recorder_clip_prev_) {
            if (save_recorder_incident_clip({})) {
                recorder_hotkey_saved_toast_.store(true, std::memory_order_release);
                push_wake();
            }
        }
        recorder_clip_prev_ = clip_down;
    } else {
        recorder_clip_prev_ = false;
    }

    // Periodic lightweight housekeeping (every 4s): detect VRChat running, check idle VRAM auto-unload,
    // and refresh live RAM/VRAM telemetry without ever blocking the UI thread.
    const std::int64_t now_ms  = steady_now_ms();
    std::int64_t       prev_ms = last_housekeeping_ms_.load(std::memory_order_acquire);
    if (now_ms - prev_ms >= 4000 && last_housekeeping_ms_.compare_exchange_strong(prev_ms, now_ms)) {
        const bool vrc_up = peer_cap_.using_process_loopback() ||
                            (audio::find_process_id_by_name(settings_.target_process_name) != 0);
        vrchat_running_.store(vrc_up, std::memory_order_release);

        if (settings_.local_llm_idle_unload_min > 0 && router_.local_running()) {
            (void)router_.unload_local_if_idle(settings_.local_llm_idle_unload_min);
        }
        if (settings_.tts_sidecar_idle_unload_min > 0 && tts_.is_sidecar_running()) {
            (void)tts_.unload_sidecar_if_idle(settings_.tts_sidecar_idle_unload_min);
        }

        const auto mem = core::probe_live_memory(settings_.whisper_gpu_device);
        {
            const std::lock_guard lock{state_mu_};
            cached_mem_ = mem;
        }
    }
}

void Coordinator::enqueue_asr(AsrJob job)
{
    // Skip speculative live partials while VRChat is running if enabled (saves ~80% of Whisper GPU/CPU spikes).
    if (job.is_partial && settings_.pause_partials_in_vrchat && vrchat_running_.load(std::memory_order_acquire)) {
        return;
    }
    const bool is_mic    = (job.dir == core::UtteranceDirection::outgoing);
    const bool use_q     = is_mic ? mic_uses_qwen_.load(std::memory_order_acquire)
                                  : peer_uses_qwen_.load(std::memory_order_acquire);
    const bool use_s     = is_mic ? mic_uses_sherpa_.load(std::memory_order_acquire)
                                  : peer_uses_sherpa_.load(std::memory_order_acquire);
    const bool reloading = asr_reload_busy_.load(std::memory_order_acquire) ||
                           whisper_.is_loading() || peer_whisper_.is_loading() ||
                           qwen_asr_.is_loading() || mic_sherpa_.is_loading() || peer_sherpa_.is_loading();
    if (use_q) {
        // Qwen3-ASR runs over HTTP to llama-server; skip speculative 550ms partials to keep finals snappy.
        if (job.is_partial) { return; }
        if (!qwen_asr_.is_model_loaded() && !reloading) { return; }
    } else if (use_s) {
        if (job.is_partial) { return; }
        const bool s_ready = (is_mic || peer_shares_mic_sherpa_.load(std::memory_order_acquire))
            ? mic_sherpa_.is_model_loaded()
            : peer_sherpa_.is_model_loaded();
        if (!s_ready && !reloading) { return; }
    } else if (is_mic || peer_shares_mic_whisper_.load(std::memory_order_acquire)) {
        if (!whisper_.is_model_loaded() && (job.is_partial || !reloading)) { return; }
    } else {
        if (!peer_whisper_.is_model_loaded() && (job.is_partial || !reloading)) { return; }
    }

    AsrStreamWorker& worker = is_mic ? mic_asr_ : peer_asr_;
    AsrEnqueueOutcome outcome{};
    {
        const std::lock_guard lock{worker.mu};
        if (!job.is_partial && !use_q && !use_s) {
            if (is_mic || peer_shares_mic_whisper_.load(std::memory_order_acquire)) {
                whisper_.abort_partial();
            } else {
                peer_whisper_.abort_partial();
            }
        }
        outcome = enqueue_bounded_asr_job(worker.queue, std::move(job));
    }
    if (outcome == AsrEnqueueOutcome::dropped_partial_busy) {
        return;
    }
    if (outcome == AsrEnqueueOutcome::dropped_oldest_final) {
        core::log::warn("ASR", "{} ASR queue saturated; dropped oldest stale utterance", is_mic ? "Mic" : "VRChat");
    }
    worker.cv.notify_one();
}

void Coordinator::enqueue_translation(TranslateJob job)
{
    TranslateLane& lane = (job.dir == core::UtteranceDirection::outgoing) ? outgoing_tx_ : incoming_tx_;
    {
        const std::lock_guard lock{lane.mu};
        // Bound queue to 6 pending utterances so a temporary API stall never builds a multi-minute backlog.
        while (lane.queue.size() >= 6) {
            lane.queue.pop_front();
        }
        lane.queue.push_back(std::move(job));
    }
    lane.cv.notify_one();
}

void Coordinator::translate_lane_loop(bool outgoing_lane)
{
    TranslateLane& lane = outgoing_lane ? outgoing_tx_ : incoming_tx_;
    while (!stop_req_.load(std::memory_order_acquire)) {
        TranslateJob job;
        {
            std::unique_lock lock{lane.mu};
            lane.cv.wait(lock, [&] { return stop_req_.load(std::memory_order_acquire) || !lane.queue.empty(); });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            job = std::move(lane.queue.front());
            lane.queue.pop_front();
        }
        translate_and_dispatch(job.dir, std::move(job.source_text), job.asr_ms, job.send_to_osc,
                               std::move(job.source_lang_override));
    }
}

void Coordinator::spawn_translate_worker(std::function<void()> fn)
{
    std::vector<TranslateWorker> finished;
    {
        const std::lock_guard wlock{workers_mu_};
        for (auto it = translate_workers_.begin(); it != translate_workers_.end();) {
            if (it->done->load(std::memory_order_acquire)) {
                finished.push_back(std::move(*it));
                it = translate_workers_.erase(it);
            } else {
                ++it;
            }
        }
        auto done_flag = std::make_shared<std::atomic<bool>>(false);
        translate_workers_.push_back(TranslateWorker{
            .done   = done_flag,
            .thread = std::jthread{[fn = std::move(fn), done_flag]() mutable {
                fn();
                done_flag->store(true, std::memory_order_release);
            }},
        });
    }
    // Completed threads join instantaneously outside `workers_mu_`, never blocking ASR or UI threads.
}

void Coordinator::asr_worker_loop(bool is_mic)
{
    AsrStreamWorker& worker               = is_mic ? mic_asr_ : peer_asr_;
    int              consecutive_failures = 0;
    bool             applied_low_prio     = false;
    bool             applied_affinity     = false;
    std::string      rolling_asr_text;
    std::string      rolling_asr_lang;
    std::int64_t     rolling_asr_ms       = 0;

    auto sync_thread_tuning = [&] {
        const bool want_low = settings_.low_priority_ai;
        if (want_low != applied_low_prio) {
            ::SetThreadPriority(::GetCurrentThread(), want_low ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL);
            applied_low_prio = want_low;
        }
        const bool want_aff = settings_.reserve_vrchat_cores;
        if (want_aff != applied_affinity) {
            const unsigned cpus = std::max(1u, std::thread::hardware_concurrency());
            const std::uint64_t full = (cpus >= 64u) ? ~std::uint64_t{0} : ((std::uint64_t{1} << cpus) - 1u);
            const std::uint64_t mask = want_aff ? core::compute_vrc_safe_affinity_mask(cpus) : full;
            if (mask != 0) {
                (void)::SetThreadAffinityMask(::GetCurrentThread(), static_cast<DWORD_PTR>(mask));
            }
            applied_affinity = want_aff;
        }
    };
    sync_thread_tuning();

    while (!stop_req_.load(std::memory_order_acquire)) {
        AsrJob job;
        {
            std::unique_lock lock{worker.mu};
            worker.cv.wait(lock, [&] { return stop_req_.load(std::memory_order_acquire) || !worker.queue.empty(); });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            job = std::move(worker.queue.front());
            worker.queue.pop_front();
        }
        sync_thread_tuning();

        // If a final utterance arrived mid-reload, wait briefly for this stream's S2T engine to finish loading
        // rather than failing or silently dropping the user's words.
        auto engine_ready = [&]() -> bool {
            const bool uq = is_mic ? mic_uses_qwen_.load(std::memory_order_acquire)
                                   : peer_uses_qwen_.load(std::memory_order_acquire);
            if (uq) { return qwen_asr_.is_model_loaded(); }
            const bool us = is_mic ? mic_uses_sherpa_.load(std::memory_order_acquire)
                                   : peer_uses_sherpa_.load(std::memory_order_acquire);
            if (us) {
                return (is_mic || peer_shares_mic_sherpa_.load(std::memory_order_acquire))
                    ? mic_sherpa_.is_model_loaded()
                    : peer_sherpa_.is_model_loaded();
            }
            if (is_mic || peer_shares_mic_whisper_.load(std::memory_order_acquire)) {
                return whisper_.is_model_loaded();
            }
            return peer_whisper_.is_model_loaded();
        };
        if (!job.is_partial && !engine_ready() && asr_reload_busy_.load(std::memory_order_acquire)) {
            std::unique_lock rlock{reload_mu_};
            reload_cv_.wait_for(rlock, std::chrono::seconds(15), [&] {
                return stop_req_.load(std::memory_order_acquire) ||
                       engine_ready() ||
                       (!reload_pending_ && !asr_reload_busy_.load(std::memory_order_acquire));
            });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
        }
        if (!engine_ready()) {
            if (is_mic && !job.is_partial && settings_.osc_enabled && settings_.osc_typing_indicator) {
                osc_.set_typing(false);
            }
            continue;
        }

        std::string my_lang_code;
        std::string lang_code;
        {
            const std::lock_guard lock{state_mu_};
            my_lang_code = snap_.my_language;
            lang_code    = is_mic ? snap_.my_language : snap_.target_language;
        }
        const bool auto_detect_peer = !is_mic && peer_auto_detect_lang_.load(std::memory_order_acquire);
        const auto&          lang_obj = core::find_language(lang_code);
        const core::Glossary g_snap   = glossary_.snapshot();
        std::string          hint;
        if (!auto_detect_peer) {
            hint = translate::build_asr_hint(lang_obj.code, g_snap);
            if (settings_.asr_rolling_context &&
                !rolling_asr_text.empty() &&
                rolling_asr_lang == lang_obj.code &&
                (steady_now_ms() - rolling_asr_ms) <= 15000) {
                hint = build_rolling_asr_prompt(hint, rolling_asr_text, 120);
            }
        }

        // Optional GTCRN neural speech enhancement on finalized Mic utterances (<10 ms CPU):
        // strips mechanical keyboard clicks, mouse clicks, and fan noise before ASR.
        if (is_mic && !job.is_partial && settings_.gtcrn_mic_denoiser && mic_gtcrn_.is_loaded()) {
            (void)mic_gtcrn_.denoise_inplace(job.samples_16k);
        }

        // Phase 3B Adaptive Acoustic Router on finalized VRChat Peer utterances:
        // - With CED-Mini (~30 ms CPU): clean speech bypasses denoiser (0 distortion), singing/guitar/music
        //   auto-engages DPDFNet 12 dB cap + tags `♪`, and optional pure-SFX guard drops non-speech soundpads.
        // - Without CED-Mini: optional standalone DPDFNet 12 dB cap enhances noisy/musical peer audio safely.
        bool peer_music_badge = false;
        if (!is_mic && !job.is_partial) {
            if (settings_.peer_ced_tagger_enabled && peer_ced_tagger_.is_loaded()) {
                const auto tags = peer_ced_tagger_.classify(job.samples_16k);
                if (tags.ok) {
                    const bool pure_non_speech = (tags.music_prob >= 0.55f || tags.sfx_prob >= 0.45f) &&
                                                 tags.speech_prob < 0.12f && tags.singing_prob < 0.12f;
                    if (settings_.peer_skip_pure_sfx && pure_non_speech) {
                        core::log::debug("AUDIO", "CED-Mini skipped pure non-speech burst ({}={:.2f}, speech={:.2f})",
                                         tags.top_label, tags.top_prob, tags.speech_prob);
                        if (recorder_.active_peer_tap()) {
                            recorder_.record_event({0, "asr_filtered", "peer", {}, {},
                                                    std::format("ced_pure_sfx: {}", tags.top_label), 0.0});
                        }
                        const std::lock_guard lock{state_mu_};
                        snap_.live_peer_partial.clear();
                        ++snap_.telemetry.hallucinations_dropped;
                        continue;
                    }
                    const bool has_music_or_sfx = (tags.music_prob >= 0.35f || tags.singing_prob >= 0.25f ||
                                                   tags.sfx_prob >= 0.30f);
                    const bool run_dpdf         = has_music_or_sfx && peer_dpdfnet_.is_loaded();
                    if (run_dpdf) {
                        (void)peer_dpdfnet_.denoise_inplace(job.samples_16k);
                    }
                    if (tags.singing_prob >= 0.30f ||
                        (tags.music_prob >= 0.55f && tags.music_prob >= tags.speech_prob * 0.75f)) {
                        peer_music_badge = true;
                    }
                    if (has_music_or_sfx || peer_music_badge) {
                        core::log::debug("AUDIO", "CED-Mini route: top={}({:.2f}) speech={:.2f} music={:.2f} sing={:.2f} sfx={:.2f} dpdf={} badge={}",
                                         tags.top_label, tags.top_prob, tags.speech_prob, tags.music_prob,
                                         tags.singing_prob, tags.sfx_prob, run_dpdf ? "on" : "off",
                                         peer_music_badge ? "yes" : "no");
                    }
                }
            } else if (settings_.peer_dpdfnet_enabled && peer_dpdfnet_.is_loaded()) {
                (void)peer_dpdfnet_.denoise_inplace(job.samples_16k);
            }
        }

        asr::TranscribeRequest req{};
        req.samples_16k       = job.samples_16k;
        req.language          = auto_detect_peer ? std::string{"auto"} : std::string{lang_obj.code};
        req.initial_prompt    = hint;
        req.threads           = settings_.whisper_threads;
        req.is_partial        = job.is_partial;
        req.dynamic_audio_ctx = settings_.whisper_dynamic_ctx;
        req.beam_size         = job.is_partial ? 1 : std::clamp(settings_.whisper_beam_size, 1, 3);

        asr::TranscribeResult res;
        const bool            use_q = is_mic ? mic_uses_qwen_.load(std::memory_order_acquire)
                                             : peer_uses_qwen_.load(std::memory_order_acquire);
        const bool            use_s = is_mic ? mic_uses_sherpa_.load(std::memory_order_acquire)
                                             : peer_uses_sherpa_.load(std::memory_order_acquire);
        asr::WhisperEngine*   w_eng = nullptr;
        if (use_q) {
            res = qwen_asr_.transcribe(req);
        } else if (use_s) {
            asr::SherpaAsrEngine& s_eng = (is_mic || peer_shares_mic_sherpa_.load(std::memory_order_acquire))
                ? mic_sherpa_
                : peer_sherpa_;
            res = s_eng.transcribe(req);
        } else {
            w_eng = (is_mic || peer_shares_mic_whisper_.load(std::memory_order_acquire))
                ? &whisper_
                : &peer_whisper_;
            res   = w_eng->transcribe(is_mic ? 0 : 1, req);
        }

        if (res.aborted) { continue; }
        if (!res.ok) {
            if (!job.is_partial) {
                ++consecutive_failures;
                core::log::warn("ASR", "{} decode failed ({}): {}",
                                is_mic ? "Mic" : "VRChat", consecutive_failures, res.error);
                {
                    const std::lock_guard lock{state_mu_};
                    if (is_mic) { snap_.live_mic_partial.clear(); }
                    else { snap_.live_peer_partial.clear(); }
                    if (consecutive_failures >= 2) {
                        snap_.last_error = res.error;
                    }
                }
                if (w_eng != nullptr && consecutive_failures >= 3 && w_eng->using_gpu()) {
                    std::string ferr;
                    if (w_eng->fallback_to_cpu_if_gpu(&ferr, lang_obj.code)) {
                        consecutive_failures = 0;
                    } else if (!ferr.empty()) {
                        core::log::error("ASR", "{} CPU fallback failed: {}", is_mic ? "Mic" : "VRChat", ferr);
                    }
                }
                push_wake();
            }
            continue;
        }
        consecutive_failures = 0;

        const auto filtered = asr::filter_asr_output(
            res.text, res.avg_no_speech_prob, g_snap.blocked_hallucinations, res.avg_logprob);
        if (!filtered.keep) {
            if (!job.is_partial) {
                core::log::debug("ASR", "Dropped [{}]: \"{}\" ({})",
                                 lang_obj.short_code, res.text, filtered.reject_reason);
                if (recorder_.active_peer_tap()) {
                    recorder_.record_event({0, "asr_filtered", is_mic ? "mic" : "peer",
                                            res.text, {}, filtered.reject_reason, res.elapsed_ms});
                }
                if (is_mic && settings_.osc_enabled && settings_.osc_typing_indicator) {
                    osc_.set_typing(false);
                }
                const std::lock_guard lock{state_mu_};
                if (is_mic) { snap_.live_mic_partial.clear(); }
                else { snap_.live_peer_partial.clear(); }
                ++snap_.telemetry.hallucinations_dropped;
            }
            continue;
        }
        if (!is_mic && !auto_detect_peer && !asr::matches_locked_asr_script(filtered.cleaned_text, lang_obj.code)) {
            if (!job.is_partial) {
                core::log::debug("ASR", "Dropped [{}]: \"{}\" (wrong language/script while locked)",
                                 lang_obj.short_code, filtered.cleaned_text);
                if (recorder_.active_peer_tap()) {
                    recorder_.record_event({0, "asr_filtered", "peer",
                                            filtered.cleaned_text, {}, "locked_script_mismatch", res.elapsed_ms});
                }
                const std::lock_guard lock{state_mu_};
                snap_.live_peer_partial.clear();
                ++snap_.telemetry.hallucinations_dropped;
            }
            continue;
        }

        const std::string eff_lang_code = (auto_detect_peer && !res.detected_language.empty())
            ? res.detected_language
            : std::string{lang_obj.code};
        const auto&       eff_lang_obj  = core::find_language(eff_lang_code);
        std::string       cleaned       = core::normalize_asr_text(filtered.cleaned_text, eff_lang_code, g_snap);
        if (peer_music_badge && !cleaned.empty()) {
            cleaned = "♪ " + cleaned;
        }

        if (job.is_partial) {
            {
                const std::lock_guard lock{state_mu_};
                if (is_mic) { snap_.live_mic_partial = cleaned; }
                else { snap_.live_peer_partial = cleaned; }
            }
            push_wake();
            continue;
        }

        {
            const std::lock_guard lock{state_mu_};
            if (is_mic) {
                snap_.live_mic_partial.clear();
                ++snap_.telemetry.mic_utterances;
            } else {
                snap_.live_peer_partial.clear();
                ++snap_.telemetry.peer_utterances;
            }
            snap_.telemetry.last_asr_ms = res.elapsed_ms;
            push_metric_ring(snap_.telemetry.asr_history, static_cast<float>(res.elapsed_ms));
            snap_.last_error.clear();
        }

        core::log::info("ASR", "{} {}{} ({:.0f} ms): {}",
                        is_mic ? "Mic" : "VRChat",
                        eff_lang_obj.short_code,
                        (auto_detect_peer && !res.detected_language.empty()) ? " [auto]" : "",
                        res.elapsed_ms,
                        cleaned);
        if (recorder_.active_peer_tap()) {
            recorder_.record_event({0, "asr_final", is_mic ? "mic" : "peer",
                                    cleaned, {}, eff_lang_code, res.elapsed_ms});
        }

        // Update rolling conversational ASR prompt memory (only with clean finalized text of >= 3 chars).
        if (core::text::utf8_char_count(cleaned) >= 3) {
            if (rolling_asr_lang != eff_lang_code || (steady_now_ms() - rolling_asr_ms) > 15000) {
                rolling_asr_text = cleaned;
            } else {
                if (!rolling_asr_text.empty()) { rolling_asr_text.push_back(' '); }
                rolling_asr_text += cleaned;
                if (core::text::utf8_char_count(rolling_asr_text) > 160) {
                    rolling_asr_text = build_rolling_asr_prompt("", rolling_asr_text, 120);
                }
            }
            rolling_asr_lang = eff_lang_code;
            rolling_asr_ms   = steady_now_ms();
        }

        if (is_mic && settings_.voice_typing_mode) {
            {
                const std::lock_guard lock{state_mu_};
                if (!voice_draft_.empty()) { voice_draft_.push_back(' '); }
                voice_draft_ += cleaned;
            }
            if (settings_.osc_enabled && settings_.osc_typing_indicator) { osc_.set_typing(false); }
            push_wake();
            continue;
        }

        // Auto-detect incoming speech already in user's own language: display directly and skip translation.
        if (auto_detect_peer && !res.detected_language.empty() && res.detected_language == my_lang_code) {
            const std::int64_t wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::system_clock::now().time_since_epoch())
                                             .count();
            const auto& my_lang = core::find_language(my_lang_code);
            core::UtteranceRecord rec{};
            {
                const std::lock_guard lock{state_mu_};
                rec.id              = next_id_++;
                rec.wall_ms         = wall_ms;
                rec.dir             = job.dir;
                rec.source_text     = cleaned;
                rec.translated_text = cleaned;
                rec.engine_name     = std::format("Detected {} (skipped)", my_lang.short_code);
                rec.asr_ms          = res.elapsed_ms;
                rec.translate_ms    = 0.0;
                rec.src_lang        = my_lang_code;
                rec.dst_lang        = my_lang_code;
                snap_.items.push_back(rec);
                if (snap_.items.size() > 300) { snap_.items.erase(snap_.items.begin()); }
            }
            session_.append(rec);
            push_wake();
            continue;
        }

        std::string src_override = (auto_detect_peer && !res.detected_language.empty())
            ? res.detected_language
            : std::string{};
        enqueue_translation(TranslateJob{
            .dir                  = job.dir,
            .source_text          = std::move(cleaned),
            .asr_ms               = res.elapsed_ms,
            .send_to_osc          = (job.dir == core::UtteranceDirection::outgoing_ru_to_ja),
            .source_lang_override = std::move(src_override),
        });
    }
}

void Coordinator::translate_and_dispatch(core::UtteranceDirection dir,
                                         std::string              source_text,
                                         double                   asr_ms,
                                         bool                     send_to_osc,
                                         std::string              source_lang_override)
{
    source_text = core::text::sanitize_utf8(source_text);
    std::uint64_t                    rec_id = 0;
    std::vector<translate::ContextTurn> ctx_turns;
    const std::int64_t wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();

    {
        const std::lock_guard lock{state_mu_};
        rec_id = next_id_++;

        const int want = settings_.context_turns;
        if (want > 0 && !snap_.items.empty()) {
            const std::size_t start = snap_.items.size() > static_cast<std::size_t>(want)
                ? snap_.items.size() - static_cast<std::size_t>(want)
                : 0;
            for (std::size_t i = start; i < snap_.items.size(); ++i) {
                const auto& it = snap_.items[i];
                // Never feed failed "[Error: ...]" strings, placeholders, 1-2 char interjections,
                // or exact-duplicate previous sends of the same phrase (which would echo an earlier tone/setting).
                if (!it.translated_text.empty() &&
                    it.translated_text != "..." &&
                    !it.translated_text.starts_with("[Error:") &&
                    !it.source_text.empty() &&
                    it.source_text != source_text &&
                    core::text::utf8_char_count(it.source_text) >= 3) {
                    ctx_turns.push_back({it.dir, core::text::sanitize_utf8(it.source_text),
                                         core::text::sanitize_utf8(it.translated_text)});
                }
            }
        }

        const bool outgoing = (dir == core::UtteranceDirection::outgoing);
        core::UtteranceRecord pending{};
        pending.id              = rec_id;
        pending.wall_ms         = wall_ms;
        pending.dir             = dir;
        pending.source_text     = source_text;
        pending.translated_text = "...";
        pending.engine_name     = "Translating...";
        pending.asr_ms          = asr_ms;
        pending.src_lang        = outgoing
            ? settings_.my_language
            : (source_lang_override.empty() ? settings_.target_language : source_lang_override);
        pending.dst_lang        = outgoing ? settings_.target_language : settings_.my_language;
        snap_.items.push_back(std::move(pending));
        if (snap_.items.size() > 300) { snap_.items.erase(snap_.items.begin()); }
    }
    push_wake();

    const core::Glossary          g_snap = glossary_.snapshot();
    translate::TranslationRequest treq{dir, source_text, std::move(ctx_turns), std::move(source_lang_override)};
    std::int64_t                  last_partial_wake_ms = 0;
    bool                          early_osc_sent       = false;
    bool                          early_tts_sent       = false;

    auto dispatch_osc_and_tts = [&](std::string_view final_text) {
        const std::string_view tr = core::text::trim(final_text);
        if (tr.empty() || tr.starts_with("[Error:")) { return; }
        if (!early_osc_sent && send_to_osc && settings_.osc_enabled) {
            const std::string payload = osc::format_chatbox_payload(tr, source_text, settings_.chatbox_format);
            osc_.send_chatbox(payload, settings_.osc_play_sfx);
            early_osc_sent = true;
        }
        if (!early_tts_sent && settings_.tts_provider != 0) {
            const bool outgoing           = (dir == core::UtteranceDirection::outgoing);
            const bool passthrough_paused = outgoing && settings_.tts_mic_passthrough;
            const bool want_tts           = !passthrough_paused &&
                                            ((settings_.tts_direction == 2) ||
                                             (!outgoing && settings_.tts_direction == 0) ||
                                             (outgoing && settings_.tts_direction == 1));
            if (want_tts) {
                tts_.speak(std::string{tr},
                           outgoing ? settings_.target_language : settings_.my_language,
                           outgoing);
                early_tts_sent = true;
            }
        }
    };

    const auto tres = router_.translate(
        treq, settings_, env_, g_snap,
        [&](std::string_view partial) {
            if (partial.empty()) { return; }
            {
                const std::lock_guard lock{state_mu_};
                for (auto& it : snap_.items) {
                    if (it.id == rec_id) {
                        it.translated_text.assign(partial);
                        break;
                    }
                }
            }
            const std::int64_t now_ms = steady_now_ms();
            if (now_ms - last_partial_wake_ms >= 33) {
                last_partial_wake_ms = now_ms;
                push_wake();
            }
        },
        &stop_req_,
        [&](std::string_view ready_translation) {
            // Fire VRChat OSC chatbox & TTS immediately once `T:` completes, ~450-1200 ms before `C:` back-check ends!
            dispatch_osc_and_tts(ready_translation);
        });

    bool osc_dispatched = early_osc_sent;
    const bool valid_osc_text = tres.ok &&
                                !core::text::trim(tres.translation).empty() &&
                                !tres.translation.starts_with("[Error:");
    if (valid_osc_text) {
        dispatch_osc_and_tts(tres.translation);
        osc_dispatched = early_osc_sent;
    } else if (!early_osc_sent && send_to_osc && settings_.osc_enabled && settings_.osc_typing_indicator) {
        osc_.set_typing(false);
    }

    core::UtteranceRecord finalized{};
    {
        const std::lock_guard lock{state_mu_};
        for (auto& it : snap_.items) {
            if (it.id == rec_id) {
                it.translated_text  = tres.ok ? tres.translation : ("[Error: " + tres.error + "]");
                it.reading_or_check = tres.reading_or_check;
                it.engine_name      = tres.engine_used;
                it.translate_ms     = tres.elapsed_ms;
                it.osc_sent         = osc_dispatched;
                finalized           = it;
                break;
            }
        }
        if (tres.ok) {
            ++snap_.telemetry.translations_ok;
            const double eff_llm_ms = (tres.line1_ms > 0.0) ? tres.line1_ms : tres.elapsed_ms;
            snap_.telemetry.last_llm_ms   = eff_llm_ms;
            snap_.telemetry.last_ttft_ms  = tres.ttft_ms;
            snap_.telemetry.last_total_ms = asr_ms + eff_llm_ms;
            push_metric_ring(snap_.telemetry.llm_history, static_cast<float>(eff_llm_ms));
            push_metric_ring(snap_.telemetry.total_history, static_cast<float>(asr_ms + eff_llm_ms));
            snap_.last_error.clear();
        } else {
            ++snap_.telemetry.translations_failed;
            snap_.last_error = tres.error;
        }
        snap_.telemetry.cache_hits = router_.cache_hits();
        snap_.telemetry.cache_size = router_.cache_size();
    }

    if (tres.ok) {
        if (tres.line1_ms > 0.0) {
            core::log::info("LLM", "[{}] {:.0f} ms (T: {:.0f} ms) -> {}",
                            tres.engine_used, tres.elapsed_ms, tres.line1_ms, tres.translation);
        } else {
            core::log::info("LLM", "[{}] {:.0f} ms -> {}", tres.engine_used, tres.elapsed_ms, tres.translation);
        }
        session_.append(finalized);
    } else {
        core::log::error("LLM", "Translation failed ({}): {}", tres.engine_used, tres.error);
    }
    if (recorder_.active_peer_tap()) {
        recorder_.record_event({0, "translation",
                                dir == core::UtteranceDirection::outgoing ? "mic" : "peer",
                                source_text,
                                tres.ok ? tres.translation : tres.error,
                                tres.engine_used,
                                tres.elapsed_ms});
    }
    push_wake();
}

void Coordinator::dispatch_raw_target_to_osc(std::string text)
{
    const std::int64_t wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
    bool sent = false;
    if (settings_.osc_enabled) {
        osc_.send_chatbox(text, settings_.osc_play_sfx);
        sent = true;
    }
    const auto& tgt_lang = core::find_language(settings_.target_language);
    core::UtteranceRecord rec{};
    {
        const std::lock_guard lock{state_mu_};
        rec.id              = next_id_++;
        rec.wall_ms         = wall_ms;
        rec.dir             = core::UtteranceDirection::outgoing;
        rec.source_text     = text;
        rec.translated_text = text;
        rec.engine_name     = std::format("Direct {}", tgt_lang.short_code);
        rec.osc_sent        = sent;
        rec.src_lang        = settings_.my_language;
        rec.dst_lang        = settings_.target_language;
        snap_.items.push_back(rec);
    }
    session_.append(rec);
    if (settings_.tts_provider != 0 && !settings_.tts_mic_passthrough &&
        (settings_.tts_direction == 1 || settings_.tts_direction == 2)) {
        tts_.speak(text, settings_.target_language, true);
    }
    push_wake();
}

void Coordinator::submit_manual_text(std::string text, bool send_raw_if_target)
{
    const std::string trimmed{core::text::trim(text)};
    if (trimmed.empty()) { return; }

    if (send_raw_if_target &&
        is_already_target_language(trimmed, settings_.my_language, settings_.target_language)) {
        dispatch_raw_target_to_osc(trimmed);
        return;
    }

    const std::string normalized = core::normalize_asr_text(trimmed, settings_.my_language, glossary_.snapshot());
    enqueue_translation(TranslateJob{
        .dir                  = core::UtteranceDirection::outgoing,
        .source_text          = normalized,
        .asr_ms               = 0.0,
        .send_to_osc          = true,
        .source_lang_override = {},
    });
}

void Coordinator::resend_to_osc(std::uint64_t item_id)
{
    std::string ja, ru;
    {
        const std::lock_guard lock{state_mu_};
        for (const auto& it : snap_.items) {
            if (it.id == item_id) {
                ja = it.translated_text;
                ru = it.source_text;
                break;
            }
        }
    }
    if (!ja.empty() && settings_.osc_enabled) {
        osc_.send_chatbox(osc::format_chatbox_payload(ja, ru, settings_.chatbox_format), settings_.osc_play_sfx);
        core::log::info("OSC", "Resent item #{} to chatbox", item_id);
    }
}

void Coordinator::clear_chatbox()
{
    osc_.clear_chatbox();
    core::log::info("OSC", "Cleared VRChat chatbox");
}

void Coordinator::send_osc_ping()
{
    if (!settings_.osc_enabled) {
        core::log::warn("OSC", "OSC is currently disabled");
        return;
    }
    const auto& my_l  = core::find_language(settings_.my_language);
    const auto& tgt_l = core::find_language(settings_.target_language);
    osc_.send_chatbox(std::format("VRC-RTT · OSC Test ({} -> {})", my_l.short_code, tgt_l.short_code),
                      settings_.osc_play_sfx);
    core::log::info("OSC", "Sent test ping to {}:{}", settings_.osc_host, settings_.osc_send_port);
}

void Coordinator::run_synthetic_test(core::UtteranceDirection dir, std::string sample_text)
{
    spawn_translate_worker([this, dir, txt = std::move(sample_text)] {
        translate_and_dispatch(dir, txt, 0.0, false);
    });
}

void Coordinator::test_provider_async(core::TranslatorProvider provider, std::string sample_text)
{
    const std::string trimmed{core::text::trim(sample_text)};
    const std::string src = trimmed.empty()
        ? std::string{core::find_language(settings_.my_language).sample_phrase}
        : trimmed;
    {
        const std::lock_guard lock{state_mu_};
        provider_test_             = ProviderTestReport{};
        provider_test_.has_result  = true;
        provider_test_.running     = true;
        provider_test_.provider    = provider;
        provider_test_.source_text = src;
        provider_test_.engine_name = core::provider_display_name(provider);
    }
    push_wake();

    spawn_translate_worker([this, provider, src] {
        const core::Glossary          g_snap = glossary_.snapshot();
        translate::TranslationRequest treq{core::UtteranceDirection::outgoing, src, {}, {}};
        const auto                    tres = router_.translate_with_provider(
            provider, treq, settings_, env_, g_snap, {}, &stop_req_);
        {
            const std::lock_guard lock{state_mu_};
            provider_test_.running          = false;
            provider_test_.has_result       = true;
            provider_test_.ok               = tres.ok;
            provider_test_.provider         = provider;
            provider_test_.source_text      = src;
            provider_test_.translated_text  = tres.translation;
            provider_test_.reading_or_check = tres.reading_or_check;
            provider_test_.engine_name      = tres.engine_used.empty()
                ? std::string{core::provider_display_name(provider)}
                : tres.engine_used;
            provider_test_.elapsed_ms       = tres.elapsed_ms;
            provider_test_.error            = tres.error;
        }
        if (tres.ok) {
            core::log::info("LLM", "Provider test [{}] ({:.0f} ms): {}",
                            tres.engine_used, tres.elapsed_ms, tres.translation);
        } else {
            core::log::warn("LLM", "Provider test [{}] failed: {}", tres.engine_used, tres.error);
        }
        push_wake();
    });
}

ProviderTestReport Coordinator::provider_test_snapshot() const
{
    const std::lock_guard lock{state_mu_};
    return provider_test_;
}

void Coordinator::fetch_opencode_models_async()
{
    const std::string base_url = env_.opencode_base_url;
    const std::string api_key  = env_.opencode_api_key;
    {
        const std::lock_guard lock{state_mu_};
        if (opencode_models_.loading) { return; }
        opencode_models_.loading = true;
        opencode_models_.error.clear();
        opencode_models_.status = "Fetching /models...";
    }
    push_wake();

    spawn_translate_worker([this, base_url, api_key] {
        const std::string url = build_models_endpoint(base_url);
        std::vector<std::pair<std::string, std::string>> headers{{"Accept", "application/json"}};
        if (!api_key.empty()) {
            headers.emplace_back("Authorization", "Bearer " + api_key);
        }
        const auto resp = core::http_get_headers(url, headers, "VRC-RTT/0.1", 8000);
        OpenCodeModelsState next{};
        next.loading = false;
        if (!resp.ok()) {
            next.error = resp.error.empty()
                ? std::format("HTTP {} from /models", resp.status_code)
                : resp.error;
            core::log::warn("LLM", "OpenCode /models fetch failed ({}): {}", url, next.error);
        } else {
            next.models = translate::parse_openai_models_list(resp.body);
            if (next.models.empty()) {
                next.error = "No models returned by endpoint";
                core::log::warn("LLM", "OpenCode /models returned 0 models from {}", url);
            } else {
                next.status = std::format("Loaded {} models", next.models.size());
                core::log::info("LLM", "OpenCode /models loaded {} models from {}", next.models.size(), url);
            }
        }
        {
            const std::lock_guard lock{state_mu_};
            if (!next.models.empty()) {
                opencode_models_.models = std::move(next.models);
            }
            opencode_models_.loading = false;
            opencode_models_.status  = std::move(next.status);
            opencode_models_.error   = std::move(next.error);
        }
        push_wake();
    });
}

OpenCodeModelsState Coordinator::opencode_models_snapshot() const
{
    const std::lock_guard lock{state_mu_};
    return opencode_models_;
}

void Coordinator::fetch_custom_models_async()
{
    const std::string base_url = env_.openai_compat_base_url;
    const std::string api_key  = env_.openai_compat_api_key;
    if (core::text::trim(base_url).empty()) {
        const std::lock_guard lock{state_mu_};
        custom_models_.loading = false;
        custom_models_.error   = "Enter a Custom Base URL first";
        push_wake();
        return;
    }
    {
        const std::lock_guard lock{state_mu_};
        if (custom_models_.loading) { return; }
        custom_models_.loading = true;
        custom_models_.error.clear();
        custom_models_.status = "Fetching /models...";
    }
    push_wake();

    spawn_translate_worker([this, base_url, api_key] {
        const std::string url = build_models_endpoint(base_url);
        std::vector<std::pair<std::string, std::string>> headers{{"Accept", "application/json"}};
        if (!api_key.empty()) {
            headers.emplace_back("Authorization", "Bearer " + api_key);
        }
        const auto resp = core::http_get_headers(url, headers, "VRC-RTT/0.1", 8000);
        OpenCodeModelsState next{};
        next.loading = false;
        if (!resp.ok()) {
            next.error = resp.error.empty()
                ? std::format("HTTP {} from /models", resp.status_code)
                : resp.error;
            core::log::warn("LLM", "Custom /models fetch failed ({}): {}", url, next.error);
        } else {
            next.models = translate::parse_openai_models_list(resp.body);
            if (next.models.empty()) {
                next.error = "No models returned by endpoint";
                core::log::warn("LLM", "Custom /models returned 0 models from {}", url);
            } else {
                next.status = std::format("Loaded {} models", next.models.size());
                core::log::info("LLM", "Custom /models loaded {} models from {}", next.models.size(), url);
            }
        }
        {
            const std::lock_guard lock{state_mu_};
            if (!next.models.empty()) {
                custom_models_.models = std::move(next.models);
            }
            custom_models_.loading = false;
            custom_models_.status  = std::move(next.status);
            custom_models_.error   = std::move(next.error);
        }
        push_wake();
    });
}

OpenCodeModelsState Coordinator::custom_models_snapshot() const
{
    const std::lock_guard lock{state_mu_};
    return custom_models_;
}

void Coordinator::fetch_remote_tts_voices_async(bool ensure_sidecar, bool report_errors)
{
    const int prov = std::clamp(settings_.tts_provider, 0, 4);
    if (prov != 2 && prov != 3) { return; }

    if (ensure_sidecar) {
        configure_tts();
    }

    std::string base = (prov == 2) ? settings_.tts_voicevox_url : settings_.tts_openai_url;
    base = std::string{core::text::trim(base)};
    while (!base.empty() && base.back() == '/') { base.pop_back(); }
    if (base.empty()) { return; }

    {
        const std::lock_guard lock{state_mu_};
        if (remote_tts_voices_.loading &&
            remote_tts_voices_.provider == prov &&
            remote_tts_voices_.endpoint_url == base) {
            return;
        }
        if (remote_tts_voices_.provider != prov || remote_tts_voices_.endpoint_url != base) {
            remote_tts_voices_.voices.clear();
        }
        remote_tts_voices_.loading      = true;
        remote_tts_voices_.provider     = prov;
        remote_tts_voices_.endpoint_url = base;
        remote_tts_voices_.error.clear();
    }
    push_wake();

    const bool        show_errors = report_errors || ensure_sidecar;
    const std::string api_key     = env_.openai_compat_api_key;
    spawn_translate_worker([this, prov, base, api_key, ensure_sidecar, show_errors] {
        TtsRemoteVoicesState next{};
        next.loading      = false;
        next.provider     = prov;
        next.endpoint_url = base;

        std::string sc_err;
        if (ensure_sidecar) {
            (void)tts_.ensure_sidecar_running(&sc_err);
        }

        const int timeout_ms = ensure_sidecar ? 10000 : 2500;
        if (prov == 2) {
            const std::string url  = base + "/speakers";
            const auto        resp = core::http_get_headers(url, {{"Accept", "application/json"}}, "VRC-RTT/0.1", timeout_ms);
            if (!resp.ok()) {
                if (show_errors) {
                    next.error = !sc_err.empty()
                        ? sc_err
                        : (resp.error.empty()
                               ? std::format("TTS server returned HTTP {} on /speakers", resp.status_code)
                               : std::format("Could not reach TTS server at {}", base));
                }
            } else {
                next.voices = audio::parse_voicevox_speakers_json(resp.body);
                if (next.voices.empty() && show_errors) {
                    next.error = "Server responded, but returned 0 speakers";
                } else if (!next.voices.empty()) {
                    core::log::info("TTS", "Loaded {} voices from {}", next.voices.size(), url);
                }
            }
        } else if (prov == 3) {
            std::string url = base;
            if (url.ends_with("/audio/speech")) {
                url.erase(url.size() - std::string_view{"/audio/speech"}.size());
            }
            url += "/audio/voices";
            std::vector<std::pair<std::string, std::string>> headers{{"Accept", "application/json"}};
            if (!api_key.empty()) {
                headers.emplace_back("Authorization", "Bearer " + api_key);
            }
            const auto resp = core::http_get_headers(url, headers, "VRC-RTT/0.1", timeout_ms);
            if (!resp.ok()) {
                if (show_errors) {
                    next.error = !sc_err.empty()
                        ? sc_err
                        : std::format("Endpoint {} does not expose /audio/voices (using built-in voice list)", base);
                }
            } else {
                next.voices = audio::parse_openai_voices_json(resp.body);
                if (!next.voices.empty()) {
                    core::log::info("TTS", "Loaded {} voices from {}", next.voices.size(), url);
                }
            }
        }

        {
            const std::lock_guard lock{state_mu_};
            if (remote_tts_voices_.provider == next.provider &&
                remote_tts_voices_.endpoint_url == next.endpoint_url) {
                remote_tts_voices_.loading = false;
                remote_tts_voices_.error   = std::move(next.error);
                if (!next.voices.empty()) {
                    remote_tts_voices_.voices = std::move(next.voices);
                }
            }
        }
        push_wake();
    });
}

TtsRemoteVoicesState Coordinator::remote_tts_voices_snapshot() const
{
    const std::lock_guard lock{state_mu_};
    return remote_tts_voices_;
}

void Coordinator::test_tts(std::string sample_text, std::string lang_code)
{
    if (settings_.tts_provider == 0) { return; }
    configure_tts();
    tts_.speak(std::move(sample_text), std::move(lang_code));
}

void Coordinator::stop_tts()
{
    tts_.cancel_all();
}

void Coordinator::toggle_tts_passthrough()
{
    settings_.tts_mic_passthrough = !settings_.tts_mic_passthrough;
    if (settings_.tts_mic_passthrough) {
        tts_.cancel_all();
    }
    (void)settings_.save(core::paths::settings_file());
    core::log::info("TTS", "Outgoing TTS {}", settings_.tts_mic_passthrough ? "paused (Mic Passthrough)" : "resumed");
    push_wake();
}

void Coordinator::stop_tts_sidecar()
{
    tts_.stop_sidecar();
    push_wake();
}

void Coordinator::clear_translation_cache()
{
    router_.clear_cache();
    {
        const std::lock_guard lock{state_mu_};
        snap_.telemetry.cache_size = 0;
        snap_.telemetry.cache_hits = router_.cache_hits();
    }
    core::log::info("LLM", "Cleared short-phrase translation cache");
    push_wake();
}

std::string Coordinator::take_voice_draft()
{
    const std::lock_guard lock{state_mu_};
    std::string           out = std::move(voice_draft_);
    voice_draft_.clear();
    return out;
}

void Coordinator::clear_history()
{
    {
        const std::lock_guard lock{state_mu_};
        snap_.items.clear();
        snap_.live_mic_partial.clear();
        snap_.live_peer_partial.clear();
    }
    push_wake();
}

void Coordinator::unload_sherpa_locked()
{
    tts_.unload_local_model();
    mic_sherpa_.unload_model();
    peer_sherpa_.unload_model();
    mic_gtcrn_.unload();
    peer_dpdfnet_.unload();
    peer_ced_tagger_.unload();
    loaded_vad_path_.clear();
    {
        const std::lock_guard lock{mic_vad_mu_};
        if (mic_ten_vad_) { mic_ten_vad_->unload(); }
    }
    {
        const std::lock_guard lock{peer_vad_mu_};
        if (peer_ten_vad_) { peer_ten_vad_->unload(); }
    }
    asr::unload_sherpa_runtime_dll();
}

void Coordinator::unload_sherpa_runtime()
{
    const std::lock_guard exec_lock{asr_reload_exec_mu_};
    unload_sherpa_locked();
    push_wake();
}

bool Coordinator::delete_model_safely(std::string_view id, std::string* err_out)
{
    const std::lock_guard exec_lock{asr_reload_exec_mu_};
    const std::string     target = models_.path_for_id(id);
    if (!target.empty() && whisper_.loaded_model_path() == target) {
        whisper_.unload_model();
    }
    if (!target.empty() && peer_whisper_.loaded_model_path() == target) {
        peer_whisper_.unload_model();
    }
    if (!target.empty() && qwen_asr_.loaded_model_path() == target) {
        qwen_asr_.unload_model();
    }
    if (!target.empty() && mic_sherpa_.loaded_model_path() == target) {
        mic_sherpa_.unload_model();
    }
    if (!target.empty() && peer_sherpa_.loaded_model_path() == target) {
        peer_sherpa_.unload_model();
    }
    if (id == "gtcrn-denoiser") {
        mic_gtcrn_.unload();
    }
    if (id == "dpdfnet-baseline") {
        peer_dpdfnet_.unload();
    }
    if (id == "ced-mini-tagger") {
        peer_ced_tagger_.unload();
    }
    if (id == settings_.active_vad_id || id == "ten-vad") {
        loaded_vad_path_.clear();
        {
            const std::lock_guard lock{mic_vad_mu_};
            if (id != "ten-vad" && mic_vad_model_) { mic_vad_model_->unload(); }
            if (mic_ten_vad_) { mic_ten_vad_->unload(); }
        }
        {
            const std::lock_guard lock{peer_vad_mu_};
            if (id != "ten-vad" && peer_vad_model_) { peer_vad_model_->unload(); }
            if (peer_ten_vad_) { peer_ten_vad_->unload(); }
        }
    }
    if (!target.empty() && router_.local_loaded_path() == target) {
        router_.stop_local();
    }
    if (id.starts_with("llama-runtime")) {
        router_.stop_local();
        qwen_asr_.unload_model();
    }
    if (const auto* e = models_.find(id); e != nullptr && e->kind == core::ModelKind::tts_model) {
        tts_.unload_local_model();
    }
    if (const auto* e = models_.find(id); e != nullptr && e->kind == core::ModelKind::tts_server) {
        tts_.stop_sidecar();
    }
    if (id == "sherpa-runtime") {
        unload_sherpa_locked();
    }
    const bool ok = models_.delete_installed(id, err_out);
    push_wake();
    return ok;
}

PipelineSnapshot Coordinator::snapshot() const
{
    PipelineSnapshot s;
    {
        const std::lock_guard lock{state_mu_};
        s          = snap_;
        s.live_mem = cached_mem_;
    }
    s.mic_rms               = last_mic_rms_.load(std::memory_order_relaxed);
    s.peer_rms              = last_peer_rms_.load(std::memory_order_relaxed);
    s.vrchat_running        = vrchat_running_.load(std::memory_order_acquire);
    s.telemetry.cache_hits  = router_.cache_hits();
    s.telemetry.cache_size  = router_.cache_size();
    s.mic_running           = mic_cap_.running();
    s.peer_running          = peer_cap_.running();
    s.peer_process_loopback = peer_cap_.using_process_loopback();
    s.vrchat_muted          = vrchat_muted_.load(std::memory_order_acquire);
    const bool mic_q        = mic_uses_qwen_.load(std::memory_order_acquire);
    const bool peer_q       = peer_uses_qwen_.load(std::memory_order_acquire);
    const bool mic_s        = mic_uses_sherpa_.load(std::memory_order_acquire);
    const bool peer_s       = peer_uses_sherpa_.load(std::memory_order_acquire);
    const bool share_w      = peer_shares_mic_whisper_.load(std::memory_order_acquire);
    const bool share_s      = peer_shares_mic_sherpa_.load(std::memory_order_acquire);
    s.mic_asr_loaded        = mic_q ? qwen_asr_.is_model_loaded()
                                    : (mic_s ? mic_sherpa_.is_model_loaded() : whisper_.is_model_loaded());
    s.peer_asr_loaded       = peer_q ? qwen_asr_.is_model_loaded()
                                     : (peer_s ? (share_s ? mic_sherpa_.is_model_loaded() : peer_sherpa_.is_model_loaded())
                                               : (share_w ? whisper_.is_model_loaded() : peer_whisper_.is_model_loaded()));
    s.whisper_loaded        = s.mic_asr_loaded || s.peer_asr_loaded;
    s.whisper_loading       = whisper_.is_loading() || peer_whisper_.is_loading() || qwen_asr_.is_loading() ||
                              mic_sherpa_.is_loading() || peer_sherpa_.is_loading() ||
                              asr_reload_busy_.load(std::memory_order_acquire);
    s.local_llm_running     = const_cast<translate::TranslationRouter&>(router_).local_running();
    s.osc_recv_bound        = osc_.receiver_bound();
    s.osc_active_send_port  = osc_.active_send_port();
    s.osc_active_recv_port  = osc_.active_recv_port();
    s.osc_query_summary     = osc_.osc_query_status().summary;
    s.tts_speaking          = tts_.is_speaking();
    s.tts_synthesizing      = tts_.is_synthesizing();
    s.tts_error             = tts_.last_error();
    const int tts_prov      = std::clamp(settings_.tts_provider, 0, 4);
    switch (tts_prov) {
    case 0: s.tts_backend_label = "Off"; break;
    case 1: s.tts_backend_label = "Windows Voice"; break;
    case 2: {
        const bool is_aivis = (settings_.tts_voicevox_url.find("10101") != std::string::npos);
        const char* base_lbl = is_aivis ? "AivisSpeech" : "VOICEVOX";
        s.tts_backend_label = tts_.is_sidecar_starting() ? std::format("{} (Starting)", base_lbl)
                            : tts_.is_sidecar_running()  ? std::format("{} (Running)", base_lbl)
                                                         : std::string{base_lbl};
        break;
    }
    case 3:
        s.tts_backend_label = tts_.is_sidecar_starting()
                                  ? std::format("{} (Starting)", settings_.tts_openai_model)
                                  : (tts_.is_sidecar_running()
                                         ? std::format("{} (Running)", settings_.tts_openai_model)
                                         : settings_.tts_openai_model);
        break;
    case 4: {
        const int         dir     = std::clamp(settings_.tts_direction, 0, 2);
        const std::string tts_lng = (dir == 1) ? settings_.target_language : settings_.my_language;
        std::string       mid     = models_.resolve_tts_model(tts_lng, settings_.tts_sherpa_model_id);
        if (!models_.is_tts_runnable(mid) && dir == 2) {
            const std::string alt = models_.resolve_tts_model(settings_.target_language, settings_.tts_sherpa_model_id);
            if (models_.is_tts_runnable(alt)) { mid = alt; }
        }
        if (const auto* e = models_.find(mid)) {
            s.tts_backend_label = std::format("Sherpa ({})", e->name);
        } else {
            s.tts_backend_label = "Sherpa Local";
        }
        s.tts_resolved_model_id = mid;
        break;
    }
    }
    s.tts_local_loaded       = tts_.is_local_model_loaded();
    s.tts_local_loading      = tts_.is_local_model_loading();
    s.tts_loaded_model_id    = tts_.sherpa_loaded_model_id();
    s.tts_sidecar_running    = tts_.is_sidecar_running();
    s.tts_sidecar_starting   = tts_.is_sidecar_starting();
    s.tts_sidecar_health_url = tts_.active_sidecar_health_url();
    s.tts_sidecar_status     = tts_.sidecar_status_text();
    s.tts_passthrough_active = settings_.tts_mic_passthrough;
    if (tts_prov == 0) {
        s.tts_status_text = "Off";
    } else if (s.tts_passthrough_active) {
        s.tts_status_text = "Paused (Mic Passthrough)";
    } else if (s.tts_sidecar_starting) {
        s.tts_status_text = !s.tts_sidecar_status.empty() ? s.tts_sidecar_status : "Starting TTS sidecar...";
    } else if (s.tts_local_loading) {
        s.tts_status_text = "Loading Sherpa voice model...";
    } else if (s.tts_speaking) {
        s.tts_status_text = std::format("Speaking · {}", s.tts_backend_label);
    } else if (s.tts_synthesizing) {
        s.tts_status_text = std::format("Synthesizing · {}", s.tts_backend_label);
    } else if (!s.tts_error.empty()) {
        s.tts_status_text = std::format("Error · {}", s.tts_error);
    } else if (tts_prov == 4 && !s.tts_local_loaded) {
        s.tts_status_text = models_.is_tts_runnable(s.tts_resolved_model_id)
            ? std::format("Standby · {}", s.tts_backend_label)
            : "Setup needed (install Sherpa TTS)";
    } else if ((tts_prov == 2 || tts_prov == 3) && settings_.tts_sidecar_enabled && !s.tts_sidecar_running) {
        s.tts_status_text = std::format("Standby (auto-starts) · {}", s.tts_backend_label);
    } else {
        s.tts_status_text = std::format("Ready · {}", s.tts_backend_label);
    }
    if (!s.tts_resolved_model_id.empty() && s.tts_loaded_model_id == s.tts_resolved_model_id) {
        s.tts_sherpa_speakers = tts_.sherpa_voice_labels();
    }
    s.active_downloads       = models_.active_downloads().size();
    s.mic_status            = mic_cap_.status_label();
    s.peer_status           = peer_cap_.status_label();
    s.mic_asr_backend       = mic_q ? qwen_asr_.runtime_backend_label()
                                    : (mic_s ? mic_sherpa_.runtime_backend_label() : whisper_.runtime_backend_label());
    s.peer_asr_backend      = peer_q ? qwen_asr_.runtime_backend_label()
                                     : (peer_s ? (share_s ? mic_sherpa_.runtime_backend_label() : peer_sherpa_.runtime_backend_label())
                                               : (share_w ? whisper_.runtime_backend_label() : peer_whisper_.runtime_backend_label()));
    s.asr_backend_label     = s.mic_asr_loaded ? s.mic_asr_backend : s.peer_asr_backend;
    s.gtcrn_loaded          = mic_gtcrn_.is_loaded();
    s.dpdfnet_loaded        = peer_dpdfnet_.is_loaded();
    s.ced_tagger_loaded     = peer_ced_tagger_.is_loaded();
    {
        const std::lock_guard lock{mic_vad_mu_};
        s.ten_vad_loaded = (mic_ten_vad_ && mic_ten_vad_->is_loaded());
        s.silero_loaded  = s.ten_vad_loaded || (mic_vad_model_ && mic_vad_model_->is_loaded());
        s.mic_speaking   = mic_seg_.is_speaking();
    }
    {
        const std::lock_guard lock{peer_vad_mu_};
        s.peer_speaking = peer_seg_.is_speaking();
    }
    s.recorder = recorder_.status();
    return s;
}

core::Json Coordinator::build_recorder_settings_snapshot() const
{
    core::Json j = core::Json::object();
    j.set("my_language", settings_.my_language);
    j.set("target_language", settings_.target_language);
    j.set("peer_auto_detect_lang", settings_.peer_auto_detect_lang);
    j.set("active_mic_asr", settings_.active_whisper_id);
    j.set("active_peer_asr", settings_.effective_peer_asr_id());
    j.set("active_vad", settings_.active_vad_id);
    j.set("mic_gain", static_cast<double>(settings_.mic_gain));
    j.set("peer_gain", static_cast<double>(settings_.peer_gain));
    j.set("mic_noise_suppression", settings_.mic_noise_suppression);
    j.set("peer_noise_suppression", settings_.peer_noise_suppression);
    j.set("gtcrn_mic_denoiser", settings_.gtcrn_mic_denoiser);
    j.set("vad_threshold", static_cast<double>(settings_.vad_threshold));
    j.set("peer_vad_threshold", static_cast<double>(settings_.peer_vad_threshold));
    j.set("vad_min_silence_ms", settings_.vad_min_silence_ms);
    j.set("peer_vad_min_silence_ms", settings_.peer_vad_min_silence_ms);
    j.set("vad_min_speech_ms", settings_.vad_min_speech_ms);
    j.set("vad_max_speech_ms", settings_.vad_max_speech_ms);
    j.set("adaptive_endpoint", settings_.adaptive_endpoint);
    j.set("peer_auto_gain", settings_.peer_auto_gain);
    j.set("peer_center_focus", settings_.peer_center_focus);
    j.set("peer_dpdfnet_enabled", settings_.peer_dpdfnet_enabled);
    j.set("peer_ced_tagger_enabled", settings_.peer_ced_tagger_enabled);
    j.set("peer_skip_pure_sfx", settings_.peer_skip_pure_sfx);
    j.set("echo_guard_enabled", settings_.echo_guard_enabled);
    j.set("echo_guard_boost", static_cast<double>(settings_.echo_guard_boost));
    j.set("primary_provider", core::provider_display_name(settings_.primary_provider));
    j.set("local_llm_id", settings_.active_local_llm_id);
    j.set("gpu_name", sys_.gpu_name);
    j.set("cpu_threads", static_cast<int>(sys_.cpu_threads));
    return j;
}

void Coordinator::apply_recorder_settings()
{
    audio::FlightRecorderConfig cfg{};
    cfg.root_dir        = core::paths::recordings_dir();
    cfg.ring_enabled    = settings_.recorder_ring_enabled;
    cfg.ring_seconds    = settings_.recorder_ring_seconds;
    cfg.include_mic     = settings_.recorder_include_mic;
    cfg.session_quality = static_cast<audio::RecorderSessionQuality>(
        std::clamp(settings_.recorder_session_quality, 0, 1));
    cfg.max_disk_mb     = settings_.recorder_max_disk_mb;
    recorder_.configure(cfg);
    peer_cap_.set_raw_tap_enabled(recorder_.active_peer_tap());
    mic_cap_.set_raw_tap_enabled(recorder_.active_mic_tap());
}

bool Coordinator::save_recorder_incident_clip(std::string tag)
{
    return recorder_.save_incident_clip(std::move(tag), build_recorder_settings_snapshot());
}

bool Coordinator::tag_last_recorder_incident(std::string tag)
{
    return recorder_.tag_last_incident(std::move(tag));
}

bool Coordinator::start_recorder_session()
{
    const bool ok = recorder_.start_session(build_recorder_settings_snapshot());
    peer_cap_.set_raw_tap_enabled(recorder_.active_peer_tap());
    mic_cap_.set_raw_tap_enabled(recorder_.active_mic_tap());
    return ok;
}

void Coordinator::stop_recorder_session()
{
    recorder_.stop_session();
    peer_cap_.set_raw_tap_enabled(recorder_.active_peer_tap());
    mic_cap_.set_raw_tap_enabled(recorder_.active_mic_tap());
}

void Coordinator::delete_all_recordings()
{
    recorder_.delete_all_recordings_async();
    peer_cap_.set_raw_tap_enabled(recorder_.active_peer_tap());
    mic_cap_.set_raw_tap_enabled(recorder_.active_mic_tap());
}

bool Coordinator::take_recorder_hotkey_toast() noexcept
{
    return recorder_hotkey_saved_toast_.exchange(false, std::memory_order_acq_rel);
}

core::SystemInfo Coordinator::sysinfo() const
{
    return sys_;
}

std::string Coordinator::export_markdown() const
{
    const std::lock_guard lock{state_mu_};
    return session_.export_markdown(snap_.items);
}

std::string Coordinator::session_jsonl_path() const
{
    return session_.session_path();
}

} // namespace vrctt::pipeline
