#include "asr/whisper_engine.hpp"

#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <utility>

#ifdef VRCRTT_HAS_WHISPER_HEADERS
#include "ggml-backend.h"
#include "parakeet.h"
#include "whisper.h"
#endif

namespace vrctt::asr {

namespace {

#ifdef VRCRTT_HAS_WHISPER_HEADERS

struct WhisperApi {
    HMODULE whisper_mod{};
    HMODULE ggml_mod{};
    bool    backends_initialized{};
    bool    loaded{};
    std::string load_error;

    using FnGgmlLoadAllFromPath = void (*)(const char*);
    using FnGgmlLoadAll         = void (*)();

    FnGgmlLoadAllFromPath ggml_load_from_path{};
    FnGgmlLoadAll         ggml_load_all{};

    decltype(&whisper_log_set)                           log_set{};
    decltype(&whisper_context_default_params)            ctx_default_params{};
    decltype(&whisper_init_from_file_with_params_no_state) init_no_state{};
    decltype(&whisper_init_state)                        init_state{};
    decltype(&whisper_free_state)                        free_state{};
    decltype(&whisper_free)                              free_ctx{};
    decltype(&whisper_full_default_params)               full_default_params{};
    decltype(&whisper_full_with_state)                   full_with_state{};
    decltype(&whisper_full_n_segments_from_state)        n_segments_state{};
    decltype(&whisper_full_get_segment_text_from_state)  segment_text_state{};
    decltype(&whisper_full_get_segment_no_speech_prob_from_state) segment_nospeech_state{};
    decltype(&whisper_full_n_tokens_from_state)          n_tokens_state{};
    decltype(&whisper_full_get_token_id_from_state)      token_id_state{};
    decltype(&whisper_full_get_token_p_from_state)       token_p_state{};
    decltype(&whisper_token_eot)                         token_eot{};
    decltype(&whisper_full_lang_id_from_state)           lang_id_state{};
    decltype(&whisper_lang_str)                          lang_str{};
    decltype(&whisper_n_audio_ctx)                       n_audio_ctx{};

    decltype(&whisper_vad_default_context_params)        vad_ctx_default_params{};
    decltype(&whisper_vad_init_from_file_with_params)    vad_init_from_file{};
    decltype(&whisper_vad_detect_speech_no_reset)        vad_detect_no_reset{};
    decltype(&whisper_vad_reset_state)                   vad_reset_state{};
    decltype(&whisper_vad_n_probs)                       vad_n_probs{};
    decltype(&whisper_vad_probs)                         vad_probs{};
    decltype(&whisper_vad_free)                          vad_free{};
};

struct ParakeetApi {
    HMODULE     mod{};
    bool        loaded{};
    std::string load_error;

    decltype(&parakeet_log_set)                           log_set{};
    decltype(&parakeet_context_default_params)            ctx_default_params{};
    decltype(&parakeet_init_from_file_with_params_no_state) init_no_state{};
    decltype(&parakeet_init_state)                        init_state{};
    decltype(&parakeet_free_state)                        free_state{};
    decltype(&parakeet_free)                              free_ctx{};
    decltype(&parakeet_full_default_params)               full_default_params{};
    decltype(&parakeet_full_with_state)                   full_with_state{};
    decltype(&parakeet_full_n_segments_from_state)        n_segments_state{};
    decltype(&parakeet_full_get_segment_text_from_state)  segment_text_state{};
    decltype(&parakeet_full_n_tokens_from_state)          n_tokens_state{};
    decltype(&parakeet_full_get_token_p_from_state)       token_p_state{};
};

std::mutex       g_api_mu;
WhisperApi       g_api;
ParakeetApi      g_parakeet_api;
std::atomic<int> g_aborting_partial_count{0};

bool is_parakeet_model_path(std::string_view p) noexcept
{
    return core::text::to_lower_ascii(p).find("parakeet") != std::string::npos;
}

void whisper_ggml_log_cb(ggml_log_level level, const char* text, void*)
{
    if (text == nullptr) { return; }
    std::string_view sv{text};
    while (!sv.empty() && (sv.back() == '\n' || sv.back() == '\r')) { sv.remove_suffix(1); }
    if (sv.empty()) { return; }
    if (level == GGML_LOG_LEVEL_ERROR) {
        if (g_aborting_partial_count.load(std::memory_order_acquire) > 0 &&
            (sv.find("whisper_full_with_state: failed to ") != std::string_view::npos ||
             sv.find("parakeet_chunk: failed to ") != std::string_view::npos ||
             sv.find("parakeet_full_with_state: failed to ") != std::string_view::npos)) {
            core::log::debug("WHISPER", "{}", sv);
        } else {
            core::log::error("WHISPER", "{}", sv);
        }
    } else if (level == GGML_LOG_LEVEL_WARN) {
        core::log::warn("WHISPER", "{}", sv);
    } else if (level == GGML_LOG_LEVEL_INFO &&
               (sv.find("Vulkan") != std::string_view::npos || sv.find("using") != std::string_view::npos ||
                sv.find("backend") != std::string_view::npos || sv.find("model") != std::string_view::npos)) {
        core::log::debug("WHISPER", "{}", sv);
    }
}

template <typename Fn>
bool resolve_fn(HMODULE mod, const char* name, Fn& out)
{
    out = reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(mod, name)));
    return out != nullptr;
}

bool ensure_api_loaded(std::string* err_out)
{
    const std::lock_guard lock{g_api_mu};
    if (g_api.loaded) { return true; }

    const std::string exe_dir = core::paths::exe_dir();
    ::SetDllDirectoryW(core::text::widen(exe_dir).c_str());

    if (g_api.ggml_mod == nullptr) {
        g_api.ggml_mod = ::LoadLibraryW(core::text::widen(core::paths::join(exe_dir, "ggml.dll")).c_str());
        if (g_api.ggml_mod == nullptr) { g_api.ggml_mod = ::LoadLibraryW(L"ggml.dll"); }
    }
    if (g_api.ggml_mod != nullptr && !g_api.backends_initialized) {
        (void)resolve_fn(g_api.ggml_mod, "ggml_backend_load_all_from_path", g_api.ggml_load_from_path);
        (void)resolve_fn(g_api.ggml_mod, "ggml_backend_load_all", g_api.ggml_load_all);
        if (g_api.ggml_load_from_path != nullptr) {
            g_api.ggml_load_from_path(exe_dir.c_str());
        } else if (g_api.ggml_load_all != nullptr) {
            g_api.ggml_load_all();
        }
        g_api.backends_initialized = true;
    }

    if (g_api.whisper_mod == nullptr) {
        g_api.whisper_mod = ::LoadLibraryW(core::text::widen(core::paths::join(exe_dir, "whisper.dll")).c_str());
        if (g_api.whisper_mod == nullptr) { g_api.whisper_mod = ::LoadLibraryW(L"whisper.dll"); }
    }
    if (g_api.whisper_mod == nullptr) {
        g_api.load_error = "whisper.dll not found next to executable (code " + std::to_string(::GetLastError()) + ")";
        if (err_out) { *err_out = g_api.load_error; }
        return false;
    }

    HMODULE m = g_api.whisper_mod;
    const bool ok =
        resolve_fn(m, "whisper_log_set", g_api.log_set) &&
        resolve_fn(m, "whisper_context_default_params", g_api.ctx_default_params) &&
        resolve_fn(m, "whisper_init_from_file_with_params_no_state", g_api.init_no_state) &&
        resolve_fn(m, "whisper_init_state", g_api.init_state) &&
        resolve_fn(m, "whisper_free_state", g_api.free_state) &&
        resolve_fn(m, "whisper_free", g_api.free_ctx) &&
        resolve_fn(m, "whisper_full_default_params", g_api.full_default_params) &&
        resolve_fn(m, "whisper_full_with_state", g_api.full_with_state) &&
        resolve_fn(m, "whisper_full_n_segments_from_state", g_api.n_segments_state) &&
        resolve_fn(m, "whisper_full_get_segment_text_from_state", g_api.segment_text_state) &&
        resolve_fn(m, "whisper_full_get_segment_no_speech_prob_from_state", g_api.segment_nospeech_state) &&
        resolve_fn(m, "whisper_vad_default_context_params", g_api.vad_ctx_default_params) &&
        resolve_fn(m, "whisper_vad_init_from_file_with_params", g_api.vad_init_from_file) &&
        resolve_fn(m, "whisper_vad_detect_speech_no_reset", g_api.vad_detect_no_reset) &&
        resolve_fn(m, "whisper_vad_reset_state", g_api.vad_reset_state) &&
        resolve_fn(m, "whisper_vad_n_probs", g_api.vad_n_probs) &&
        resolve_fn(m, "whisper_vad_probs", g_api.vad_probs) &&
        resolve_fn(m, "whisper_vad_free", g_api.vad_free);

    // Optional token-probability inspection for low-confidence non-speech rejection.
    (void)resolve_fn(m, "whisper_full_n_tokens_from_state", g_api.n_tokens_state);
    (void)resolve_fn(m, "whisper_full_get_token_id_from_state", g_api.token_id_state);
    (void)resolve_fn(m, "whisper_full_get_token_p_from_state", g_api.token_p_state);
    (void)resolve_fn(m, "whisper_token_eot", g_api.token_eot);
    (void)resolve_fn(m, "whisper_full_lang_id_from_state", g_api.lang_id_state);
    (void)resolve_fn(m, "whisper_lang_str", g_api.lang_str);
    (void)resolve_fn(m, "whisper_n_audio_ctx", g_api.n_audio_ctx);

    if (!ok) {
        g_api.load_error = "whisper.dll missing required v1.9+ VAD/state exports";
        if (err_out) { *err_out = g_api.load_error; }
        return false;
    }

    g_api.log_set(whisper_ggml_log_cb, nullptr);
    g_api.loaded = true;
    core::log::info("ASR", "Loaded whisper.dll + ggml backends from {}", exe_dir);
    return true;
}

bool ensure_parakeet_api_loaded(std::string* err_out)
{
    if (!ensure_api_loaded(err_out)) { return false; }
    const std::lock_guard lock{g_api_mu};
    if (g_parakeet_api.loaded) { return true; }

    const std::string exe_dir = core::paths::exe_dir();
    if (g_parakeet_api.mod == nullptr) {
        g_parakeet_api.mod = ::LoadLibraryW(core::text::widen(core::paths::join(exe_dir, "parakeet.dll")).c_str());
        if (g_parakeet_api.mod == nullptr) { g_parakeet_api.mod = ::LoadLibraryW(L"parakeet.dll"); }
    }
    if (g_parakeet_api.mod == nullptr) {
        g_parakeet_api.load_error = "parakeet.dll not found next to executable (code " + std::to_string(::GetLastError()) + ")";
        if (err_out) { *err_out = g_parakeet_api.load_error; }
        return false;
    }

    HMODULE m = g_parakeet_api.mod;
    const bool ok =
        resolve_fn(m, "parakeet_log_set", g_parakeet_api.log_set) &&
        resolve_fn(m, "parakeet_context_default_params", g_parakeet_api.ctx_default_params) &&
        resolve_fn(m, "parakeet_init_from_file_with_params_no_state", g_parakeet_api.init_no_state) &&
        resolve_fn(m, "parakeet_init_state", g_parakeet_api.init_state) &&
        resolve_fn(m, "parakeet_free_state", g_parakeet_api.free_state) &&
        resolve_fn(m, "parakeet_free", g_parakeet_api.free_ctx) &&
        resolve_fn(m, "parakeet_full_default_params", g_parakeet_api.full_default_params) &&
        resolve_fn(m, "parakeet_full_with_state", g_parakeet_api.full_with_state) &&
        resolve_fn(m, "parakeet_full_n_segments_from_state", g_parakeet_api.n_segments_state) &&
        resolve_fn(m, "parakeet_full_get_segment_text_from_state", g_parakeet_api.segment_text_state);

    (void)resolve_fn(m, "parakeet_full_n_tokens_from_state", g_parakeet_api.n_tokens_state);
    (void)resolve_fn(m, "parakeet_full_get_token_p_from_state", g_parakeet_api.token_p_state);

    if (!ok) {
        g_parakeet_api.load_error = "parakeet.dll missing required exports";
        if (err_out) { *err_out = g_parakeet_api.load_error; }
        return false;
    }

    g_parakeet_api.log_set(whisper_ggml_log_cb, nullptr);
    g_parakeet_api.loaded = true;
    core::log::info("ASR", "Loaded parakeet.dll from {}", exe_dir);
    return true;
}

#else

bool ensure_api_loaded(std::string* err_out)
{
    if (err_out) { *err_out = "Built with VRCRTT_BUILD_WHISPER=OFF"; }
    return false;
}

#endif

} // namespace

int compute_dynamic_audio_ctx(std::size_t samples_16k, int max_ctx) noexcept
{
    if (samples_16k == 0 || max_ctx <= 0) { return 0; }
    // Whisper uses 20 ms per audio_ctx frame (320 samples @ 16 kHz; 1500 frames = 30.0s).
    // Add +1.5s (+75 frames) tail margin so trailing syllables & attention tails are never clipped.
    const std::size_t raw_frames = (samples_16k + 319u) / 320u + 75u;
    static constexpr int k_buckets[] = {256, 384, 512, 768, 1024};
    for (int b : k_buckets) {
        if (b >= max_ctx) { return 0; }
        if (raw_frames <= static_cast<std::size_t>(b)) { return b; }
    }
    return 0; // Fall back to full model context (1500) for long >19s clips
}

SileroVadInstance::~SileroVadInstance()
{
    unload();
}

bool SileroVadInstance::load(std::string_view model_path, int n_threads)
{
    unload();
#ifdef VRCRTT_HAS_WHISPER_HEADERS
    if (!ensure_api_loaded(nullptr)) { return false; }
    const std::lock_guard lock{mu_};
    auto                  vp = g_api.vad_ctx_default_params();
    vp.n_threads             = (std::max)(1, n_threads);
    vp.use_gpu               = false; // Silero VAD is <0.2 ms on CPU; keep GPU 100% free for ASR & VRChat.
    const std::string p{model_path};
    vctx_ = g_api.vad_init_from_file(p.c_str(), vp);
    if (vctx_ == nullptr) {
        loaded_.store(false, std::memory_order_release);
        core::log::warn("VAD", "Failed to load Silero VAD model from {}", p);
        return false;
    }
    // Zero LSTM hidden/cell tensors (ggml_aligned_malloc does not zero-initialize reused heap blocks).
    g_api.vad_reset_state(static_cast<whisper_vad_context*>(vctx_));
    loaded_.store(true, std::memory_order_release);
    core::log::info("VAD", "Loaded Silero VAD ({})", p);
    return true;
#else
    (void)model_path;
    (void)n_threads;
    return false;
#endif
}

void SileroVadInstance::unload()
{
#ifdef VRCRTT_HAS_WHISPER_HEADERS
    const std::lock_guard lock{mu_};
    loaded_.store(false, std::memory_order_release);
    if (vctx_ != nullptr && g_api.loaded) {
        g_api.vad_free(static_cast<whisper_vad_context*>(vctx_));
        vctx_ = nullptr;
    }
#endif
}

void SileroVadInstance::reset_state()
{
#ifdef VRCRTT_HAS_WHISPER_HEADERS
    const std::lock_guard lock{mu_};
    if (vctx_ != nullptr && g_api.loaded) {
        g_api.vad_reset_state(static_cast<whisper_vad_context*>(vctx_));
    }
#endif
}

bool SileroVadInstance::evaluate(std::span<const float> samples_16k, std::vector<float>& probs_out)
{
#ifdef VRCRTT_HAS_WHISPER_HEADERS
    const std::lock_guard lock{mu_};
    if (vctx_ == nullptr || !g_api.loaded || samples_16k.empty()) { return false; }
    auto* vc = static_cast<whisper_vad_context*>(vctx_);
    if (!g_api.vad_detect_no_reset(vc, samples_16k.data(), static_cast<int>(samples_16k.size()))) {
        return false;
    }
    const int    n = g_api.vad_n_probs(vc);
    const float* p = g_api.vad_probs(vc);
    if (n <= 0 || p == nullptr) {
        probs_out.clear();
        return false;
    }
    probs_out.resize(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(p[i])) {
            core::log::warn("VAD", "Silero VAD returned non-finite prob; resetting LSTM state");
            g_api.vad_reset_state(vc);
            probs_out.clear();
            return false;
        }
        probs_out[static_cast<std::size_t>(i)] = std::clamp(p[i], 0.0f, 1.0f);
    }
    return true;
#else
    (void)samples_16k;
    (void)probs_out;
    return false;
#endif
}

WhisperEngine::~WhisperEngine()
{
    unload_model();
}

bool WhisperEngine::ensure_dll_loaded(std::string* err_out)
{
    return ensure_api_loaded(err_out);
}

bool WhisperEngine::load_model(std::string_view model_path,
                               bool             use_gpu,
                               std::string*     err_out,
                               std::string_view warm_lang,
                               int              gpu_device)
{
    const int req_dev = use_gpu ? (std::max)(0, gpu_device) : -1;
    const std::lock_guard load_lock{load_mu_};
    {
        const std::lock_guard lock{mu_};
        if (model_loaded_.load(std::memory_order_acquire) && model_path_ == model_path &&
            active_gpu_.load(std::memory_order_acquire) == use_gpu &&
            active_gpu_device_.load(std::memory_order_acquire) == req_dev) {
            abort_partial_.store(false, std::memory_order_release);
            return true;
        }
    }

    struct LoadingGuard {
        std::atomic<bool>& flag;
        explicit LoadingGuard(std::atomic<bool>& f) noexcept : flag{f} { flag.store(true, std::memory_order_release); }
        ~LoadingGuard() { flag.store(false, std::memory_order_release); }
    } loading_guard{loading_};

    std::string api_err;
    if (!ensure_api_loaded(&api_err)) {
        if (err_out) { *err_out = api_err; }
        return false;
    }

#ifdef VRCRTT_HAS_WHISPER_HEADERS
    const bool want_parakeet = is_parakeet_model_path(model_path);
    if (want_parakeet && !ensure_parakeet_api_loaded(&api_err)) {
        if (err_out) { *err_out = api_err; }
        return false;
    }

    void* prev_ctx      = nullptr;
    void* prev_st       = nullptr;
    bool  prev_parakeet = false;
    {
        const std::lock_guard lock{mu_};
        model_loaded_.store(false, std::memory_order_release);
        active_gpu_.store(false, std::memory_order_release);
        prev_parakeet = is_parakeet_.exchange(false, std::memory_order_acq_rel);
        prev_ctx      = std::exchange(ctx_, nullptr);
        prev_st       = std::exchange(state_, nullptr);
        model_path_.clear();
    }
    if (prev_parakeet && g_parakeet_api.loaded) {
        if (prev_st != nullptr) { g_parakeet_api.free_state(static_cast<parakeet_state*>(prev_st)); }
        if (prev_ctx != nullptr) { g_parakeet_api.free_ctx(static_cast<parakeet_context*>(prev_ctx)); }
    } else if (!prev_parakeet && g_api.loaded) {
        if (prev_st != nullptr) { g_api.free_state(static_cast<whisper_state*>(prev_st)); }
        if (prev_ctx != nullptr) { g_api.free_ctx(static_cast<whisper_context*>(prev_ctx)); }
    }

    const std::string p{model_path};
    if (want_parakeet) {
        parakeet_context_params pcp = g_parakeet_api.ctx_default_params();
        pcp.use_gpu                 = use_gpu;
        if (use_gpu && gpu_device >= 0) {
            pcp.gpu_device = gpu_device;
        }
        parakeet_context* pctx = g_parakeet_api.init_no_state(p.c_str(), pcp);
        if (pctx == nullptr && use_gpu) {
            core::log::warn("ASR", "GPU init failed for Parakeet {}, retrying CPU backend", p);
            pcp.use_gpu = false;
            pctx        = g_parakeet_api.init_no_state(p.c_str(), pcp);
            use_gpu     = false;
        }
        if (pctx == nullptr) {
            if (err_out) { *err_out = "Failed to initialize Parakeet model: " + p; }
            core::log::error("ASR", "Failed to load Parakeet model {}", p);
            return false;
        }
        parakeet_state* pst = g_parakeet_api.init_state(pctx);
        if (pst == nullptr) {
            g_parakeet_api.free_ctx(pctx);
            if (err_out) { *err_out = "Failed to allocate Parakeet inference state"; }
            return false;
        }
        if (use_gpu) {
            std::vector<float> warm(8000, 0.0f);
            parakeet_full_params pp = g_parakeet_api.full_default_params(PARAKEET_SAMPLING_GREEDY);
            pp.n_threads            = 2;
            pp.no_context           = true;
            (void)g_parakeet_api.full_with_state(pctx, pst, pp, warm.data(), static_cast<int>(warm.size()));
        }
        {
            const std::lock_guard lock{mu_};
            ctx_        = pctx;
            state_      = pst;
            model_path_ = p;
            abort_partial_.store(false, std::memory_order_release);
            is_parakeet_.store(true, std::memory_order_release);
            active_gpu_.store(use_gpu, std::memory_order_release);
            active_gpu_device_.store(use_gpu ? (std::max)(0, gpu_device) : -1, std::memory_order_release);
            model_loaded_.store(true, std::memory_order_release);
        }
        core::log::info("ASR", "Parakeet model ready ({}, backend={}{})", p,
                        use_gpu ? "GPU/Vulkan" : "CPU",
                        (use_gpu && gpu_device >= 0) ? (" #" + std::to_string(gpu_device)) : "");
        return true;
    }

    whisper_context_params cp = g_api.ctx_default_params();
    cp.use_gpu                = use_gpu;
    cp.flash_attn             = use_gpu;
    if (use_gpu && gpu_device >= 0) {
        cp.gpu_device = gpu_device;
    }

    whisper_context*  ctx = g_api.init_no_state(p.c_str(), cp);
    if (ctx == nullptr && use_gpu) {
        core::log::warn("ASR", "GPU init failed for {}, retrying CPU backend", p);
        cp.use_gpu    = false;
        cp.flash_attn = false;
        ctx           = g_api.init_no_state(p.c_str(), cp);
        use_gpu       = false;
    }
    if (ctx == nullptr) {
        if (err_out) { *err_out = "Failed to initialize Whisper model: " + p; }
        core::log::error("ASR", "Failed to load model {}", p);
        return false;
    }

    whisper_state* st = g_api.init_state(ctx);
    if (st == nullptr) {
        g_api.free_ctx(ctx);
        if (err_out) { *err_out = "Failed to allocate Whisper inference state"; }
        return false;
    }

    // Pre-compile Vulkan shaders / warm compute buffers here on the background loader thread
    // so the very first spoken utterance transcribes immediately instead of stalling 9-12 seconds.
    if (use_gpu) {
        std::vector<float> warm(8000, 0.0f); // 0.5s silence
        whisper_full_params wp = g_api.full_default_params(WHISPER_SAMPLING_GREEDY);
        wp.n_threads           = 2;
        wp.translate           = false;
        wp.no_context          = true;
        wp.no_timestamps       = true;
        wp.single_segment      = true;
        wp.print_special       = false;
        wp.print_progress      = false;
        wp.print_realtime      = false;
        wp.print_timestamps    = false;
        wp.temperature         = 0.0f;
        wp.temperature_inc     = 0.0f;
        wp.greedy.best_of      = 1;
        const std::string warm_lang_str = warm_lang.empty()
            ? std::string{"en"}
            : (warm_lang == "zh-tw" ? std::string{"zh"} : std::string{warm_lang});
        wp.max_tokens          = 1;
        wp.audio_ctx           = 256;
        wp.language            = warm_lang_str.c_str();
        (void)g_api.full_with_state(ctx, st, wp, warm.data(), static_cast<int>(warm.size()));
    }

    {
        const std::lock_guard lock{mu_};
        ctx_        = ctx;
        state_      = st;
        model_path_ = p;
        abort_partial_.store(false, std::memory_order_release);
        active_gpu_.store(use_gpu, std::memory_order_release);
        active_gpu_device_.store(use_gpu ? (std::max)(0, gpu_device) : -1, std::memory_order_release);
        model_loaded_.store(true, std::memory_order_release);
    }
    core::log::info("ASR", "Whisper model ready ({}, backend={}{})", p,
                    use_gpu ? "GPU/Vulkan" : "CPU",
                    (use_gpu && gpu_device >= 0) ? (" #" + std::to_string(gpu_device)) : "");
    return true;
#else
    (void)model_path;
    (void)use_gpu;
    (void)warm_lang;
    if (err_out) { *err_out = "Whisper runtime not compiled"; }
    return false;
#endif
}

void WhisperEngine::unload_model()
{
    const std::lock_guard load_lock{load_mu_};
#ifdef VRCRTT_HAS_WHISPER_HEADERS
    void* old_ctx      = nullptr;
    void* old_st       = nullptr;
    bool  was_parakeet = false;
    {
        const std::lock_guard lock{mu_};
        model_loaded_.store(false, std::memory_order_release);
        active_gpu_.store(false, std::memory_order_release);
        was_parakeet = is_parakeet_.exchange(false, std::memory_order_acq_rel);
        old_ctx      = std::exchange(ctx_, nullptr);
        old_st       = std::exchange(state_, nullptr);
        model_path_.clear();
    }
    if (was_parakeet && g_parakeet_api.loaded) {
        if (old_st != nullptr) { g_parakeet_api.free_state(static_cast<parakeet_state*>(old_st)); }
        if (old_ctx != nullptr) { g_parakeet_api.free_ctx(static_cast<parakeet_context*>(old_ctx)); }
    } else if (!was_parakeet && g_api.loaded) {
        if (old_st != nullptr) { g_api.free_state(static_cast<whisper_state*>(old_st)); }
        if (old_ctx != nullptr) { g_api.free_ctx(static_cast<whisper_context*>(old_ctx)); }
    }
#endif
}

bool WhisperEngine::is_dll_loaded() const noexcept
{
#ifdef VRCRTT_HAS_WHISPER_HEADERS
    const std::lock_guard lock{g_api_mu};
    return g_api.loaded;
#else
    return false;
#endif
}

bool WhisperEngine::is_model_loaded() const noexcept
{
    return model_loaded_.load(std::memory_order_acquire);
}

std::string WhisperEngine::loaded_model_path() const
{
    const std::lock_guard lock{mu_};
    return model_path_;
}

std::string WhisperEngine::runtime_backend_label() const
{
    if (loading_.load(std::memory_order_acquire)) { return "Loading..."; }
    if (!model_loaded_.load(std::memory_order_acquire)) { return "Unloaded"; }
    const bool pk = is_parakeet_.load(std::memory_order_acquire);
    if (active_gpu_.load(std::memory_order_acquire)) {
        const int dev = active_gpu_device_.load(std::memory_order_acquire);
        if (pk) {
            return (dev > 0) ? ("Parakeet Vulkan #" + std::to_string(dev)) : "Parakeet Vulkan";
        }
        return (dev > 0) ? ("Vulkan GPU #" + std::to_string(dev)) : "Vulkan GPU";
    }
    return pk ? "Parakeet CPU" : "CPU SIMD";
}

bool WhisperEngine::fallback_to_cpu_if_gpu(std::string* err_out, std::string_view warm_lang)
{
    std::string path;
    bool        was_gpu = false;
    {
        const std::lock_guard lock{mu_};
        if (!model_loaded_.load(std::memory_order_acquire)) { return false; }
        path    = model_path_;
        was_gpu = active_gpu_.load(std::memory_order_acquire);
    }
    if (!was_gpu || path.empty()) { return false; }
    core::log::warn("ASR", "Whisper GPU decoding failed repeatedly; falling back to CPU SIMD ({})", path);
    return load_model(path, false, err_out, warm_lang);
}

TranscribeResult WhisperEngine::transcribe(int stream_slot, const TranscribeRequest& req)
{
    TranscribeResult out;
    if (req.samples_16k.empty()) {
        out.error = "Empty audio buffer";
        return out;
    }

#ifdef VRCRTT_HAS_WHISPER_HEADERS
    const std::lock_guard lock{mu_};
    if (!g_api.loaded || ctx_ == nullptr) {
        out.error = "Whisper model not loaded";
        return out;
    }

    (void)stream_slot;
    if (!req.is_partial) {
        abort_partial_.store(false, std::memory_order_release);
    } else if (abort_partial_.load(std::memory_order_acquire)) {
        out.aborted = true;
        return out;
    }

    if (is_parakeet_.load(std::memory_order_acquire)) {
        if (!g_parakeet_api.loaded || ctx_ == nullptr || state_ == nullptr) {
            out.error = "Parakeet model not loaded";
            return out;
        }
        auto* pctx = static_cast<parakeet_context*>(ctx_);
        auto* pst  = static_cast<parakeet_state*>(state_);

        parakeet_full_params pp = g_parakeet_api.full_default_params(PARAKEET_SAMPLING_GREEDY);
        pp.n_threads            = (std::max)(1, req.threads);
        pp.no_context           = true;
        // Leave `pp.audio_ctx = 0` (exact utterance mel length): `parakeet.cpp`'s TDT decoder steps across all
        // `T_enc` frames up to `audio_ctx/8`, so padding `audio_ctx` beyond actual speech causes trailing hallucinations.

        struct PkAbortState {
            std::atomic<bool>* flag;
            bool               is_partial;
            bool               counted{false};
            ~PkAbortState()
            {
                if (counted) { g_aborting_partial_count.fetch_sub(1, std::memory_order_acq_rel); }
            }
        } pk_abort{&abort_partial_, req.is_partial, false};
        if (req.is_partial) {
            pp.abort_callback = [](void* ud) -> bool {
                auto*      a  = static_cast<PkAbortState*>(ud);
                const bool ab = a->is_partial && a->flag->load(std::memory_order_acquire);
                if (ab && !a->counted) {
                    a->counted = true;
                    g_aborting_partial_count.fetch_add(1, std::memory_order_acq_rel);
                }
                return ab;
            };
            pp.abort_callback_user_data = &pk_abort;
        }

        const auto t0 = std::chrono::steady_clock::now();
        const int  rc = g_parakeet_api.full_with_state(pctx, pst, pp, req.samples_16k.data(),
                                                       static_cast<int>(req.samples_16k.size()));
        const auto t1 = std::chrono::steady_clock::now();
        out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        if (req.is_partial && abort_partial_.load(std::memory_order_acquire)) {
            out.aborted = true;
            return out;
        }
        if (rc != 0) {
            out.error = "parakeet_full_with_state returned " + std::to_string(rc);
            return out;
        }

        const int n_seg    = g_parakeet_api.n_segments_state(pst);
        double    lp_sum   = 0.0;
        int       lp_count = 0;
        for (int i = 0; i < n_seg; ++i) {
            const char* txt = g_parakeet_api.segment_text_state(pst, i);
            if (txt != nullptr) { out.text.append(txt); }
            if (g_parakeet_api.n_tokens_state && g_parakeet_api.token_p_state) {
                const int n_tok = g_parakeet_api.n_tokens_state(pst, i);
                for (int t = 0; t < n_tok; ++t) {
                    const float p = (std::max)(1e-7f, g_parakeet_api.token_p_state(pst, i, t));
                    lp_sum += std::log(static_cast<double>(p));
                    ++lp_count;
                }
            }
        }
        out.text = std::string{core::text::trim(core::text::sanitize_utf8(out.text))};
        if (!req.language.empty() && req.language != "auto") {
            out.detected_language = std::string{req.language};
        }
        if (lp_count > 0) { out.avg_logprob = static_cast<float>(lp_sum / static_cast<double>(lp_count)); }
        out.avg_no_speech_prob = out.text.empty() ? 1.0f : 0.0f;
        out.ok                 = true;
        return out;
    }

    auto* ctx = static_cast<whisper_context*>(ctx_);
    auto* st  = static_cast<whisper_state*>(state_);
    if (st == nullptr) {
        out.error = "Whisper state missing";
        return out;
    }

    // Fast real-time decoding with temperature_inc=0 and bounded max_tokens:
    // 4-layer distilled Whisper Turbo and Kotoba decoders exhibit phrase-duplication loops under beam search
    // on short utterances, so clamp them to Greedy (beam=1) while allowing Beam Search (2-3) on full 24/32-layer models.
    const std::string model_lo       = core::text::to_lower_ascii(model_path_);
    const bool        is_turbo_model = (model_lo.find("turbo") != std::string::npos);
    const bool        is_distilled   = (model_lo.find("kotoba") != std::string::npos);
    const bool        use_beam       = (!req.is_partial && req.beam_size >= 2 && !is_turbo_model && !is_distilled);
    whisper_full_params wp = g_api.full_default_params(
        use_beam ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY);
    wp.n_threads           = (std::max)(1, req.threads);
    wp.translate           = false;
    wp.no_context          = true;
    wp.no_timestamps       = true;
    wp.single_segment      = true;
    wp.print_special       = false;
    wp.print_progress      = false;
    wp.print_realtime      = false;
    wp.print_timestamps    = false;
    wp.suppress_blank      = true;
    wp.suppress_nst        = true;
    wp.temperature         = 0.0f;
    wp.temperature_inc     = 0.0f;
    if (use_beam) {
        wp.beam_search.beam_size = std::clamp(req.beam_size, 2, 5);
    } else {
        wp.greedy.best_of = 1;
    }
    // Japanese BPE uses ~2 tokens per character; 192 prevents clipping longer sentences while still blocking runaway loops.
    wp.max_tokens          = req.is_partial ? 64 : 192;
    if (req.dynamic_audio_ctx) {
        const int model_max = g_api.n_audio_ctx ? g_api.n_audio_ctx(ctx) : 1500;
        wp.audio_ctx        = compute_dynamic_audio_ctx(req.samples_16k.size(), model_max);
    }

    const std::string lang_str     = (req.language.empty() || req.language == "auto")
        ? std::string{"auto"}
        : (req.language == "zh-tw" ? std::string{"zh"} : std::string{req.language});
    const std::string prompt_str   = (is_distilled || lang_str == "auto") ? std::string{} : std::string{req.initial_prompt};
    wp.n_max_text_ctx = prompt_str.empty() ? 0 : 128;
    wp.language       = lang_str.c_str();
    wp.initial_prompt = prompt_str.empty() ? nullptr : prompt_str.c_str();

    struct AbortState {
        std::atomic<bool>* flag;
        bool               is_partial;
        bool               counted{false};
        ~AbortState()
        {
            if (counted) { g_aborting_partial_count.fetch_sub(1, std::memory_order_acq_rel); }
        }
    } abort_ctx{&abort_partial_, req.is_partial, false};

    if (req.is_partial) {
        wp.abort_callback = [](void* ud) -> bool {
            auto* a       = static_cast<AbortState*>(ud);
            const bool ab = a->is_partial && a->flag->load(std::memory_order_acquire);
            if (ab && !a->counted) {
                a->counted = true;
                g_aborting_partial_count.fetch_add(1, std::memory_order_acq_rel);
            }
            return ab;
        };
        wp.abort_callback_user_data = &abort_ctx;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const int  rc = g_api.full_with_state(ctx, st, wp, req.samples_16k.data(), static_cast<int>(req.samples_16k.size()));
    const auto t1 = std::chrono::steady_clock::now();
    out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (req.is_partial && abort_partial_.load(std::memory_order_acquire)) {
        out.aborted = true;
        return out;
    }
    if (rc != 0) {
        out.error = "whisper_full_with_state returned " + std::to_string(rc);
        return out;
    }

    const int    n_seg    = g_api.n_segments_state(st);
    float        ns_sum   = 0.0f;
    double       lp_sum   = 0.0;
    int          lp_count = 0;
    const auto   eot_tok  = g_api.token_eot ? g_api.token_eot(ctx) : -1;
    for (int i = 0; i < n_seg; ++i) {
        const char* txt = g_api.segment_text_state(st, i);
        if (txt != nullptr) { out.text.append(txt); }
        ns_sum += g_api.segment_nospeech_state(st, i);
        if (g_api.n_tokens_state && g_api.token_id_state && g_api.token_p_state && eot_tok >= 0) {
            const int n_tok = g_api.n_tokens_state(st, i);
            for (int t = 0; t < n_tok; ++t) {
                if (g_api.token_id_state(st, i, t) < eot_tok) {
                    const float p = (std::max)(1e-7f, g_api.token_p_state(st, i, t));
                    lp_sum += std::log(static_cast<double>(p));
                    ++lp_count;
                }
            }
        }
    }
    // Repair any mid-codepoint UTF-8 truncation when Whisper hits max_tokens on BPE byte tokens.
    out.text = core::text::sanitize_utf8(out.text);
    if (g_api.lang_id_state && g_api.lang_str) {
        const int lid = g_api.lang_id_state(st);
        if (lid >= 0) {
            if (const char* ls = g_api.lang_str(lid); ls != nullptr && ls[0] != '\0') {
                out.detected_language = core::text::to_lower_ascii(ls);
            }
        }
    }
    if (out.detected_language.empty() && lang_str != "auto") {
        out.detected_language = lang_str;
    }
    if (n_seg > 0) { out.avg_no_speech_prob = ns_sum / static_cast<float>(n_seg); }
    if (lp_count > 0) { out.avg_logprob = static_cast<float>(lp_sum / static_cast<double>(lp_count)); }
    out.ok = true;
    return out;
#else
    (void)stream_slot;
    out.error = "Whisper runtime not compiled";
    return out;
#endif
}

std::unique_ptr<SileroVadInstance> WhisperEngine::create_vad()
{
    if (!ensure_dll_loaded(nullptr)) { return nullptr; }
    return std::make_unique<SileroVadInstance>();
}

} // namespace vrctt::asr
