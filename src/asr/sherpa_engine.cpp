#include "asr/sherpa_engine.hpp"

#include "core/log.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <utility>

#include "asr/sherpa_c_api.h"

namespace vrctt::asr {

namespace {

struct SherpaApi {
    HMODULE     mod{};
    std::string dll_path;
    bool        loaded{};
    std::string load_error;

    decltype(&SherpaOnnxCreateVoiceActivityDetector)   vad_create{};
    decltype(&SherpaOnnxDestroyVoiceActivityDetector)  vad_destroy{};
    decltype(&SherpaOnnxVoiceActivityDetectorAcceptWaveform) vad_accept{};
    decltype(&SherpaOnnxVoiceActivityDetectorDetected) vad_detected{};
    decltype(&SherpaOnnxVoiceActivityDetectorClear)    vad_clear{};
    decltype(&SherpaOnnxVoiceActivityDetectorReset)    vad_reset{};

    decltype(&SherpaOnnxCreateOfflineSpeechDenoiser)   sd_create{};
    decltype(&SherpaOnnxDestroyOfflineSpeechDenoiser)  sd_destroy{};
    decltype(&SherpaOnnxOfflineSpeechDenoiserRun)      sd_run{};
    decltype(&SherpaOnnxDestroyDenoisedAudio)          sd_free_audio{};

    decltype(&SherpaOnnxCreateAudioTagging)              at_create{};
    decltype(&SherpaOnnxDestroyAudioTagging)             at_destroy{};
    decltype(&SherpaOnnxAudioTaggingCreateOfflineStream) at_create_stream{};
    decltype(&SherpaOnnxAudioTaggingCompute)             at_compute{};
    decltype(&SherpaOnnxAudioTaggingFreeResults)         at_free_results{};

    decltype(&SherpaOnnxCreateOfflineRecognizer)       asr_create{};
    decltype(&SherpaOnnxDestroyOfflineRecognizer)      asr_destroy{};
    decltype(&SherpaOnnxCreateOfflineStream)           stream_create{};
    decltype(&SherpaOnnxDestroyOfflineStream)          stream_destroy{};
    decltype(&SherpaOnnxAcceptWaveformOffline)         stream_accept{};
    decltype(&SherpaOnnxDecodeOfflineStream)           stream_decode{};
    decltype(&SherpaOnnxGetOfflineStreamResult)        stream_result{};
    decltype(&SherpaOnnxDestroyOfflineRecognizerResult) result_destroy{};

    decltype(&SherpaOnnxCreateOfflineTts)               tts_create{};
    decltype(&SherpaOnnxDestroyOfflineTts)              tts_destroy{};
    decltype(&SherpaOnnxOfflineTtsSampleRate)           tts_sample_rate{};
    decltype(&SherpaOnnxOfflineTtsNumSpeakers)          tts_num_speakers{};
    decltype(&SherpaOnnxOfflineTtsGenerateWithConfig)   tts_generate_cfg{};
    decltype(&SherpaOnnxDestroyOfflineTtsGeneratedAudio) tts_destroy_audio{};
};

std::mutex g_sherpa_mu;
SherpaApi  g_sherpa;

template <typename Fn>
bool resolve_fn(HMODULE mod, const char* name, Fn& out)
{
    out = reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(mod, name)));
    return out != nullptr;
}

bool ensure_sherpa_loaded(std::string_view dll_path, std::string* err_out)
{
    const std::lock_guard lock{g_sherpa_mu};
    if (g_sherpa.loaded) { return true; }

    if (dll_path.empty()) {
        g_sherpa.load_error = "Sherpa-ONNX runtime not installed (download in Models section 4)";
        if (err_out) { *err_out = g_sherpa.load_error; }
        return false;
    }

    const std::wstring wdll = core::text::widen(dll_path);
    const std::wstring wdir = std::filesystem::path{wdll}.parent_path().wstring();

    // Load using LOAD_WITH_ALTERED_SEARCH_PATH so `onnxruntime.dll` sitting next to `sherpa-onnx-c-api.dll` resolves cleanly.
    HMODULE mod = ::LoadLibraryExW(wdll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (mod == nullptr) {
        ::SetDllDirectoryW(wdir.c_str());
        mod = ::LoadLibraryW(wdll.c_str());
    }
    if (mod == nullptr) {
        g_sherpa.load_error = "Failed to load sherpa-onnx-c-api.dll (code " + std::to_string(::GetLastError()) + ")";
        if (err_out) { *err_out = g_sherpa.load_error; }
        return false;
    }

    const bool ok =
        resolve_fn(mod, "SherpaOnnxCreateVoiceActivityDetector", g_sherpa.vad_create) &&
        resolve_fn(mod, "SherpaOnnxDestroyVoiceActivityDetector", g_sherpa.vad_destroy) &&
        resolve_fn(mod, "SherpaOnnxVoiceActivityDetectorAcceptWaveform", g_sherpa.vad_accept) &&
        resolve_fn(mod, "SherpaOnnxVoiceActivityDetectorDetected", g_sherpa.vad_detected) &&
        resolve_fn(mod, "SherpaOnnxVoiceActivityDetectorClear", g_sherpa.vad_clear) &&
        resolve_fn(mod, "SherpaOnnxVoiceActivityDetectorReset", g_sherpa.vad_reset) &&
        resolve_fn(mod, "SherpaOnnxCreateOfflineRecognizer", g_sherpa.asr_create) &&
        resolve_fn(mod, "SherpaOnnxDestroyOfflineRecognizer", g_sherpa.asr_destroy) &&
        resolve_fn(mod, "SherpaOnnxCreateOfflineStream", g_sherpa.stream_create) &&
        resolve_fn(mod, "SherpaOnnxDestroyOfflineStream", g_sherpa.stream_destroy) &&
        resolve_fn(mod, "SherpaOnnxAcceptWaveformOffline", g_sherpa.stream_accept) &&
        resolve_fn(mod, "SherpaOnnxDecodeOfflineStream", g_sherpa.stream_decode) &&
        resolve_fn(mod, "SherpaOnnxGetOfflineStreamResult", g_sherpa.stream_result) &&
        resolve_fn(mod, "SherpaOnnxDestroyOfflineRecognizerResult", g_sherpa.result_destroy);

    // Optional GTCRN / DPDFNet speech denoiser exports (present in sherpa-onnx v1.11+ / v2.0+)
    (void)resolve_fn(mod, "SherpaOnnxCreateOfflineSpeechDenoiser", g_sherpa.sd_create);
    (void)resolve_fn(mod, "SherpaOnnxDestroyOfflineSpeechDenoiser", g_sherpa.sd_destroy);
    (void)resolve_fn(mod, "SherpaOnnxOfflineSpeechDenoiserRun", g_sherpa.sd_run);
    (void)resolve_fn(mod, "SherpaOnnxDestroyDenoisedAudio", g_sherpa.sd_free_audio);

    // Optional Audio Tagging exports (CED-Mini / Zipformer)
    (void)resolve_fn(mod, "SherpaOnnxCreateAudioTagging", g_sherpa.at_create);
    (void)resolve_fn(mod, "SherpaOnnxDestroyAudioTagging", g_sherpa.at_destroy);
    (void)resolve_fn(mod, "SherpaOnnxAudioTaggingCreateOfflineStream", g_sherpa.at_create_stream);
    (void)resolve_fn(mod, "SherpaOnnxAudioTaggingCompute", g_sherpa.at_compute);
    (void)resolve_fn(mod, "SherpaOnnxAudioTaggingFreeResults", g_sherpa.at_free_results);

    // Optional OfflineTts exports (stubbed in -no-tts-lib, active in full -lib runtime)
    (void)resolve_fn(mod, "SherpaOnnxCreateOfflineTts", g_sherpa.tts_create);
    (void)resolve_fn(mod, "SherpaOnnxDestroyOfflineTts", g_sherpa.tts_destroy);
    (void)resolve_fn(mod, "SherpaOnnxOfflineTtsSampleRate", g_sherpa.tts_sample_rate);
    (void)resolve_fn(mod, "SherpaOnnxOfflineTtsNumSpeakers", g_sherpa.tts_num_speakers);
    (void)resolve_fn(mod, "SherpaOnnxOfflineTtsGenerateWithConfig", g_sherpa.tts_generate_cfg);
    (void)resolve_fn(mod, "SherpaOnnxDestroyOfflineTtsGeneratedAudio", g_sherpa.tts_destroy_audio);

    if (!ok) {
        ::FreeLibrary(mod);
        g_sherpa.load_error = "sherpa-onnx-c-api.dll is missing required v2.x exports";
        if (err_out) { *err_out = g_sherpa.load_error; }
        return false;
    }

    g_sherpa.mod      = mod;
    g_sherpa.dll_path = std::string{dll_path};
    g_sherpa.loaded   = true;
    core::log::info("ASR", "Loaded Sherpa-ONNX C API from {}", dll_path);
    return true;
}

std::string find_file_matching(std::string_view dir,
                               std::string_view prefix,
                               std::string_view suffix,
                               std::string_view prefer_substr = "int8")
{
    std::error_code ec;
    const auto      root = std::filesystem::path{core::text::widen(dir)};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }

    std::string fallback;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_regular_file(ec)) { continue; }
        const std::string name = core::text::to_lower_ascii(core::text::narrow(entry.path().filename().wstring()));
        if (!prefix.empty() && !name.starts_with(prefix)) { continue; }
        if (!suffix.empty() && !name.ends_with(suffix)) { continue; }
        const std::string full = core::text::narrow(entry.path().wstring());
        if (!prefer_substr.empty() && name.find(prefer_substr) != std::string::npos) {
            return full;
        }
        if (fallback.empty()) { fallback = full; }
    }
    return fallback;
}

} // namespace

std::string find_sherpa_dll_in_dir(std::string_view runtime_dir)
{
    return find_file_matching(runtime_dir, "sherpa-onnx-c-api", ".dll", {});
}

void unload_sherpa_runtime_dll() noexcept
{
    const std::lock_guard lock{g_sherpa_mu};
    if (g_sherpa.mod != nullptr) {
        ::FreeLibrary(g_sherpa.mod);
    }
    g_sherpa = SherpaApi{};
}

bool acquire_sherpa_tts_api(std::string_view dll_path, SherpaTtsApi& out, std::string* err_out)
{
    out = SherpaTtsApi{};
    if (!ensure_sherpa_loaded(dll_path, err_out)) {
        return false;
    }
    const std::lock_guard lock{g_sherpa_mu};
    const std::string     lo_path = core::text::to_lower_ascii(g_sherpa.dll_path);
    if (lo_path.find("-no-tts") != std::string::npos) {
        if (err_out) {
            *err_out = "Installed Sherpa-ONNX runtime is `-no-tts-lib`. Click Upgrade in Models -> Local Engine Runtimes to enable local TTS.";
        }
        return false;
    }
    if (!g_sherpa.tts_create || !g_sherpa.tts_destroy || !g_sherpa.tts_sample_rate ||
        !g_sherpa.tts_num_speakers || !g_sherpa.tts_generate_cfg || !g_sherpa.tts_destroy_audio) {
        if (err_out) {
            *err_out = "Loaded sherpa-onnx-c-api.dll is missing OfflineTts exports.";
        }
        return false;
    }
    out.create_tts = reinterpret_cast<const void* (*)(const void*)>(g_sherpa.tts_create);
    out.destroy_tts = reinterpret_cast<void (*)(const void*)>(g_sherpa.tts_destroy);
    out.sample_rate = reinterpret_cast<std::int32_t (*)(const void*)>(g_sherpa.tts_sample_rate);
    out.num_speakers = reinterpret_cast<std::int32_t (*)(const void*)>(g_sherpa.tts_num_speakers);
    out.generate_with_config =
        reinterpret_cast<const void* (*)(const void*, const char*, const void*, void*, void*)>(
            g_sherpa.tts_generate_cfg);
    out.destroy_audio = reinterpret_cast<void (*)(const void*)>(g_sherpa.tts_destroy_audio);
    return true;
}

SherpaAsrKind classify_sherpa_asr_id(std::string_view model_id) noexcept
{
    if (model_id.find("sensevoice") != std::string_view::npos ||
        model_id.find("sense-voice") != std::string_view::npos) {
        return SherpaAsrKind::sense_voice;
    }
    if (model_id.find("gigaam") != std::string_view::npos ||
        model_id.find("giga-am") != std::string_view::npos) {
        return SherpaAsrKind::gigaam;
    }
    if (model_id.find("parakeet") != std::string_view::npos) {
        return SherpaAsrKind::parakeet;
    }
    if (model_id.find("moonshine") != std::string_view::npos) {
        return SherpaAsrKind::moonshine;
    }
    return SherpaAsrKind::unknown;
}

std::string normalize_sherpa_lang_code(std::string_view raw_lang)
{
    std::string s = core::text::to_lower_ascii(core::text::trim(raw_lang));
    // SenseVoice wraps tags like `<|ja|>`, `<|zh|>`, `<|yue|>`, `<|en|>`, `<|ko|>`
    if (s.starts_with("<|") && s.ends_with("|>") && s.size() > 4) {
        s = s.substr(2, s.size() - 4);
    }
    if (s == "yue" || s == "cmn" || s == "zh-cn") { return "zh"; }
    if (s == "nospeech" || s == "unknown" || s == "auto") { return {}; }
    return s;
}

std::string_view normalize_sensevoice_lang(std::string_view iso_code) noexcept
{
    if (iso_code == "zh" || iso_code == "zh-tw" || iso_code == "zh-cn" || iso_code == "cmn") { return "zh"; }
    if (iso_code == "ja")  { return "ja"; }
    if (iso_code == "ko")  { return "ko"; }
    if (iso_code == "en")  { return "en"; }
    if (iso_code == "yue") { return "yue"; }
    return "auto";
}

// ---------------------------------------------------------------------------
// SherpaTenVadInstance
// ---------------------------------------------------------------------------

SherpaTenVadInstance::~SherpaTenVadInstance()
{
    unload();
}

bool SherpaTenVadInstance::load(std::string_view sherpa_dll_path, std::string_view model_path, float threshold, int n_threads)
{
    unload();
    std::string err;
    if (!ensure_sherpa_loaded(sherpa_dll_path, &err)) {
        core::log::warn("VAD", "TEN VAD unavailable: {}", err);
        return false;
    }

    const std::lock_guard lock{mu_};
    const std::string     mpath{model_path};

    SherpaOnnxVadModelConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.ten_vad.model                = mpath.c_str();
    cfg.ten_vad.threshold            = std::clamp(threshold, 0.15f, 0.90f);
    cfg.ten_vad.min_silence_duration = 0.01f;
    cfg.ten_vad.min_speech_duration  = 0.01f;
    cfg.ten_vad.window_size          = 256; // 16 ms @ 16 kHz (TEN VAD native hop)
    cfg.ten_vad.max_speech_duration  = 30.0f;
    cfg.sample_rate                  = 16000;
    cfg.num_threads                  = (std::max)(1, n_threads);
    cfg.provider                     = "cpu";
    cfg.debug                        = 0;

    const auto* v = g_sherpa.vad_create(&cfg, 5.0f);
    if (v == nullptr) {
        core::log::warn("VAD", "Failed to initialize TEN VAD from {}", mpath);
        return false;
    }
    vad_ = v;
    loaded_.store(true, std::memory_order_release);
    core::log::info("VAD", "Loaded TEN VAD (16 ms frames, {})", mpath);
    return true;
}

void SherpaTenVadInstance::unload()
{
    const std::lock_guard lock{mu_};
    loaded_.store(false, std::memory_order_release);
    if (vad_ != nullptr && g_sherpa.loaded) {
        g_sherpa.vad_destroy(static_cast<const SherpaOnnxVoiceActivityDetector*>(vad_));
        vad_ = nullptr;
    }
}

void SherpaTenVadInstance::reset_state()
{
    const std::lock_guard lock{mu_};
    if (vad_ != nullptr && g_sherpa.loaded) {
        g_sherpa.vad_reset(static_cast<const SherpaOnnxVoiceActivityDetector*>(vad_));
    }
}

bool SherpaTenVadInstance::evaluate(std::span<const float> samples_16k, std::vector<float>& probs_out)
{
    const std::lock_guard lock{mu_};
    if (vad_ == nullptr || !g_sherpa.loaded || samples_16k.size() < 512) { return false; }

    auto*             v      = static_cast<const SherpaOnnxVoiceActivityDetector*>(vad_);
    const std::size_t n_wins = samples_16k.size() / 512u;
    probs_out.resize(n_wins);

    for (std::size_t w = 0; w < n_wins; ++w) {
        const float* base = samples_16k.data() + w * 512u;
        // Run two native 256-sample (16 ms) TEN VAD frames per 32 ms VadSegmenter window.
        g_sherpa.vad_accept(v, base, 256);
        const int d0 = g_sherpa.vad_detected(v);
        g_sherpa.vad_accept(v, base + 256, 256);
        const int d1 = g_sherpa.vad_detected(v);
        g_sherpa.vad_clear(v); // Keep internal segment queue empty; VadSegmenter manages pre-roll & hysteresis.

        if (d0 && d1) {
            probs_out[w] = 0.95f;
        } else if (d0 || d1) {
            probs_out[w] = 0.72f;
        } else {
            probs_out[w] = 0.05f;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// SherpaGtcrnDenoiser
// ---------------------------------------------------------------------------

SherpaGtcrnDenoiser::~SherpaGtcrnDenoiser()
{
    unload();
}

bool SherpaGtcrnDenoiser::load(std::string_view sherpa_dll_path, std::string_view model_path, int n_threads)
{
    unload();
    std::string err;
    if (!ensure_sherpa_loaded(sherpa_dll_path, &err)) {
        return false;
    }
    if (!g_sherpa.sd_create || !g_sherpa.sd_destroy || !g_sherpa.sd_run || !g_sherpa.sd_free_audio) {
        core::log::warn("AUDIO", "Loaded Sherpa-ONNX DLL does not export GTCRN speech denoiser API");
        return false;
    }

    const std::lock_guard lock{mu_};
    const std::string     mpath{model_path};

    SherpaOnnxOfflineSpeechDenoiserConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.model.gtcrn.model = mpath.c_str();
    cfg.model.num_threads = std::clamp(n_threads, 1, 2);
    cfg.model.provider    = "cpu";
    cfg.model.debug       = 0;

    const auto* sd = g_sherpa.sd_create(&cfg);
    if (sd == nullptr) {
        core::log::warn("AUDIO", "Failed to load GTCRN neural denoiser from {}", mpath);
        return false;
    }
    sd_         = sd;
    model_path_ = mpath;
    is_dpdfnet_.store(false, std::memory_order_release);
    loaded_.store(true, std::memory_order_release);
    core::log::info("AUDIO", "Loaded GTCRN neural speech denoiser ({})", mpath);
    return true;
}

bool SherpaGtcrnDenoiser::load_dpdfnet(std::string_view sherpa_dll_path,
                                       std::string_view model_path,
                                       float            attenuation_limit_db,
                                       int              n_threads)
{
    unload();
    std::string err;
    if (!ensure_sherpa_loaded(sherpa_dll_path, &err)) {
        return false;
    }
    if (!g_sherpa.sd_create || !g_sherpa.sd_destroy || !g_sherpa.sd_run || !g_sherpa.sd_free_audio) {
        core::log::warn("AUDIO", "Loaded Sherpa-ONNX DLL does not export speech denoiser API");
        return false;
    }

    const std::lock_guard lock{mu_};
    const std::string     mpath{model_path};

    SherpaOnnxOfflineSpeechDenoiserConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.model.dpdfnet.model                = mpath.c_str();
    cfg.model.dpdfnet.attenuation_limit_db = std::clamp(attenuation_limit_db, 0.0f, 100.0f);
    cfg.model.num_threads                  = std::clamp(n_threads, 1, 2);
    cfg.model.provider                     = "cpu";
    cfg.model.debug                        = 0;

    const auto* sd = g_sherpa.sd_create(&cfg);
    if (sd == nullptr) {
        core::log::warn("AUDIO", "Failed to load DPDFNet neural denoiser from {}", mpath);
        return false;
    }
    sd_         = sd;
    model_path_ = mpath;
    is_dpdfnet_.store(true, std::memory_order_release);
    loaded_.store(true, std::memory_order_release);
    core::log::info("AUDIO", "Loaded DPDFNet neural speech denoiser (atten={:.0f} dB, {})",
                    cfg.model.dpdfnet.attenuation_limit_db, mpath);
    return true;
}

void SherpaGtcrnDenoiser::unload()
{
    const std::lock_guard lock{mu_};
    loaded_.store(false, std::memory_order_release);
    is_dpdfnet_.store(false, std::memory_order_release);
    if (sd_ != nullptr && g_sherpa.loaded && g_sherpa.sd_destroy) {
        g_sherpa.sd_destroy(static_cast<const SherpaOnnxOfflineSpeechDenoiser*>(sd_));
        sd_ = nullptr;
    }
    model_path_.clear();
}

std::string SherpaGtcrnDenoiser::loaded_model_path() const
{
    const std::lock_guard lock{mu_};
    return model_path_;
}

bool SherpaGtcrnDenoiser::denoise_inplace(std::vector<float>& samples_16k)
{
    if (samples_16k.empty()) { return false; }
    const std::lock_guard lock{mu_};
    if (sd_ == nullptr || !g_sherpa.loaded || !g_sherpa.sd_run) { return false; }

    const auto* out = g_sherpa.sd_run(
        static_cast<const SherpaOnnxOfflineSpeechDenoiser*>(sd_),
        samples_16k.data(),
        static_cast<int32_t>(samples_16k.size()),
        16000);
    if (out == nullptr || out->samples == nullptr || out->n <= 0) {
        if (out != nullptr) { g_sherpa.sd_free_audio(out); }
        return false;
    }
    samples_16k.assign(out->samples, out->samples + out->n);
    g_sherpa.sd_free_audio(out);
    return true;
}

// ---------------------------------------------------------------------------
// SherpaAudioTagger (CED-Mini AudioSet scene classifier)
// ---------------------------------------------------------------------------

SherpaAudioTagger::~SherpaAudioTagger()
{
    unload();
}

bool SherpaAudioTagger::load(std::string_view sherpa_dll_path,
                             std::string_view ced_model_path,
                             std::string_view labels_csv_path,
                             int              n_threads)
{
    unload();
    std::string err;
    if (!ensure_sherpa_loaded(sherpa_dll_path, &err)) {
        return false;
    }
    if (!g_sherpa.at_create || !g_sherpa.at_destroy || !g_sherpa.at_create_stream ||
        !g_sherpa.at_compute || !g_sherpa.at_free_results || !g_sherpa.stream_accept || !g_sherpa.stream_destroy) {
        core::log::warn("AUDIO", "Loaded Sherpa-ONNX DLL does not export AudioTagging API");
        return false;
    }

    const std::lock_guard lock{mu_};
    const std::string     mpath{ced_model_path};
    const std::string     lpath{labels_csv_path};

    SherpaOnnxAudioTaggingConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.model.ced         = mpath.c_str();
    cfg.model.num_threads = std::clamp(n_threads, 1, 2);
    cfg.model.provider    = "cpu";
    cfg.model.debug       = 0;
    cfg.labels            = lpath.c_str();
    cfg.top_k             = 6;

    const auto* t = g_sherpa.at_create(&cfg);
    if (t == nullptr) {
        core::log::warn("AUDIO", "Failed to load CED-Mini Audio Tagger from {}", mpath);
        return false;
    }
    tagger_     = t;
    model_path_ = mpath;
    loaded_.store(true, std::memory_order_release);
    core::log::info("AUDIO", "Loaded CED-Mini Audio Event Tagger ({})", mpath);
    return true;
}

void SherpaAudioTagger::unload()
{
    const std::lock_guard lock{mu_};
    loaded_.store(false, std::memory_order_release);
    if (tagger_ != nullptr && g_sherpa.loaded && g_sherpa.at_destroy) {
        g_sherpa.at_destroy(static_cast<const SherpaOnnxAudioTagging*>(tagger_));
        tagger_ = nullptr;
    }
    model_path_.clear();
}

std::string SherpaAudioTagger::loaded_model_path() const
{
    const std::lock_guard lock{mu_};
    return model_path_;
}

AudioSceneTags SherpaAudioTagger::classify(std::span<const float> samples_16k, int top_k)
{
    AudioSceneTags out{};
    if (samples_16k.size() < 3200u) { return out; } // Need >= 200 ms for reliable AudioSet tagging

    const std::lock_guard lock{mu_};
    if (tagger_ == nullptr || !g_sherpa.loaded || !g_sherpa.at_compute) { return out; }

    const auto* at     = static_cast<const SherpaOnnxAudioTagging*>(tagger_);
    const auto* stream = g_sherpa.at_create_stream(at);
    if (stream == nullptr) { return out; }

    g_sherpa.stream_accept(stream, 16000, samples_16k.data(), static_cast<int32_t>(samples_16k.size()));
    const auto* const* events = g_sherpa.at_compute(at, stream, std::clamp(top_k, 1, 12));
    if (events != nullptr) {
        out.ok = true;
        for (int i = 0; events[i] != nullptr; ++i) {
            const auto& ev   = *events[i];
            const float prob = ev.prob;
            const std::string name_lo = core::text::to_lower_ascii(ev.name ? std::string_view{ev.name} : std::string_view{});
            if (i == 0) {
                out.top_label = ev.name ? std::string{ev.name} : std::string{};
                out.top_prob  = prob;
            }
            if (name_lo.find("speech") != std::string::npos ||
                name_lo.find("conversation") != std::string::npos ||
                name_lo.find("narration") != std::string::npos ||
                name_lo.find("whispering") != std::string::npos ||
                name_lo.find("babbling") != std::string::npos) {
                out.speech_prob = std::max(out.speech_prob, prob);
            }
            if (name_lo.find("singing") != std::string::npos ||
                name_lo.find("choir") != std::string::npos ||
                name_lo.find("chant") != std::string::npos ||
                name_lo.find("vocal music") != std::string::npos ||
                name_lo.find("rapping") != std::string::npos) {
                out.singing_prob = std::max(out.singing_prob, prob);
            }
            if (name_lo.find("music") != std::string::npos ||
                name_lo.find("guitar") != std::string::npos ||
                name_lo.find("plucked") != std::string::npos ||
                name_lo.find("piano") != std::string::npos ||
                name_lo.find("drum") != std::string::npos ||
                name_lo.find("accordion") != std::string::npos ||
                name_lo.find("synthesizer") != std::string::npos) {
                out.music_prob = std::max(out.music_prob, prob);
            }
            if (name_lo.find("sound effect") != std::string::npos ||
                name_lo.find("siren") != std::string::npos ||
                name_lo.find("horn") != std::string::npos ||
                name_lo.find("explosion") != std::string::npos ||
                name_lo.find("gunshot") != std::string::npos ||
                name_lo.find("alarm") != std::string::npos ||
                name_lo.find("beep") != std::string::npos ||
                name_lo.find("buzzer") != std::string::npos ||
                name_lo.find("applause") != std::string::npos) {
                out.sfx_prob = std::max(out.sfx_prob, prob);
            }
        }
        g_sherpa.at_free_results(events);
    }
    g_sherpa.stream_destroy(stream);
    return out;
}

// ---------------------------------------------------------------------------
// SherpaAsrEngine
// ---------------------------------------------------------------------------

SherpaAsrEngine::~SherpaAsrEngine()
{
    unload_model();
}

bool SherpaAsrEngine::load_model(std::string_view sherpa_dll_path,
                                 std::string_view model_dir,
                                 std::string_view model_id,
                                 int              n_threads,
                                 std::string*     err_out,
                                 std::string_view language)
{
    const SherpaAsrKind kind     = classify_sherpa_asr_id(model_id);
    const std::string   eff_lang = (kind == SherpaAsrKind::sense_voice)
        ? std::string{normalize_sensevoice_lang(language)}
        : std::string{};

    const std::lock_guard load_lock{load_mu_};
    {
        const std::lock_guard lock{mu_};
        if (model_loaded_.load(std::memory_order_acquire) && model_dir_ == model_dir &&
            model_id_ == model_id && loaded_lang_ == eff_lang) {
            return true;
        }
    }

    struct LoadingGuard {
        std::atomic<bool>& flag;
        explicit LoadingGuard(std::atomic<bool>& f) noexcept : flag{f} { flag.store(true, std::memory_order_release); }
        ~LoadingGuard() { flag.store(false, std::memory_order_release); }
    } guard{loading_};

    std::string api_err;
    if (!ensure_sherpa_loaded(sherpa_dll_path, &api_err)) {
        if (err_out) { *err_out = api_err; }
        return false;
    }

    if (kind == SherpaAsrKind::unknown) {
        if (err_out) { *err_out = "Unsupported Sherpa-ONNX ASR model family: " + std::string{model_id}; }
        return false;
    }

    const std::string tokens = find_file_matching(model_dir, "tokens", ".txt", {});
    if (tokens.empty()) {
        if (err_out) { *err_out = "tokens.txt not found inside " + std::string{model_dir}; }
        return false;
    }

    SherpaOnnxOfflineRecognizerConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.feat_config.sample_rate = 16000;
    cfg.feat_config.feature_dim = 80;
    cfg.model_config.tokens     = tokens.c_str();
    cfg.model_config.num_threads = std::clamp(n_threads, 1, 4);
    cfg.model_config.provider   = "cpu";
    cfg.model_config.debug      = 0;
    cfg.decoding_method         = "greedy_search";
    cfg.max_active_paths        = 4;

    // Backing strings must stay alive until `asr_create(&cfg)` returns.
    std::string f1, f2, f3, f4, f5;

    if (kind == SherpaAsrKind::sense_voice) {
        f1 = find_file_matching(model_dir, "model", ".onnx", "int8");
        if (f1.empty()) {
            if (err_out) { *err_out = "SenseVoice model.onnx not found in " + std::string{model_dir}; }
            return false;
        }
        cfg.model_config.sense_voice.model    = f1.c_str();
        cfg.model_config.sense_voice.language = eff_lang.c_str();
        cfg.model_config.sense_voice.use_itn  = 1;
    } else if (kind == SherpaAsrKind::parakeet || kind == SherpaAsrKind::gigaam) {
        f1 = find_file_matching(model_dir, "encoder", ".onnx", "int8");
        f2 = find_file_matching(model_dir, "decoder", ".onnx", "int8");
        f3 = find_file_matching(model_dir, "joiner", ".onnx", "int8");
        if (!f1.empty() && !f2.empty() && !f3.empty()) {
            cfg.model_config.transducer.encoder = f1.c_str();
            cfg.model_config.transducer.decoder = f2.c_str();
            cfg.model_config.transducer.joiner  = f3.c_str();
            cfg.model_config.model_type         = "nemo_transducer";
        } else {
            // Hybrid NeMo Parakeet TDT-CTC JA or GigaAM CTC exports as a single `model.int8.onnx` NeMo CTC model.
            f1 = find_file_matching(model_dir, "model", ".onnx", "int8");
            if (f1.empty()) {
                if (err_out) { *err_out = "NeMo ONNX model files missing in " + std::string{model_dir}; }
                return false;
            }
            cfg.model_config.nemo_ctc.model = f1.c_str();
        }
    } else if (kind == SherpaAsrKind::moonshine) {
        f1 = find_file_matching(model_dir, "preprocess", ".onnx", {});
        f2 = find_file_matching(model_dir, "encoder", ".ort", {});
        if (f2.empty()) { f2 = find_file_matching(model_dir, "encoder", ".onnx", "int8"); }
        f3 = find_file_matching(model_dir, "uncached_decode", ".onnx", "int8");
        f4 = find_file_matching(model_dir, "cached_decode", ".onnx", "int8");
        f5 = find_file_matching(model_dir, "decoder_model_merged", ".ort", {});
        if (f5.empty()) { f5 = find_file_matching(model_dir, "decoder_model_merged", ".onnx", "int8"); }
        if (f2.empty() || (f5.empty() && (f1.empty() || f3.empty() || f4.empty()))) {
            if (err_out) { *err_out = "Moonshine model files missing in " + std::string{model_dir}; }
            return false;
        }
        if (!f1.empty()) { cfg.model_config.moonshine.preprocessor = f1.c_str(); }
        cfg.model_config.moonshine.encoder = f2.c_str();
        if (!f3.empty()) { cfg.model_config.moonshine.uncached_decoder = f3.c_str(); }
        if (!f4.empty()) { cfg.model_config.moonshine.cached_decoder = f4.c_str(); }
        if (!f5.empty()) { cfg.model_config.moonshine.merged_decoder = f5.c_str(); }
    }

    const void* prev = nullptr;
    {
        const std::lock_guard lock{mu_};
        model_loaded_.store(false, std::memory_order_release);
        prev = std::exchange(rec_, nullptr);
        model_dir_.clear();
        model_id_.clear();
        loaded_lang_.clear();
    }
    if (prev != nullptr && g_sherpa.loaded) {
        g_sherpa.asr_destroy(static_cast<const SherpaOnnxOfflineRecognizer*>(prev));
    }

    const auto* next = g_sherpa.asr_create(&cfg);
    if (next == nullptr) {
        if (err_out) { *err_out = "SherpaOnnxCreateOfflineRecognizer failed for " + std::string{model_id}; }
        core::log::error("ASR", "Failed to load Sherpa-ONNX model {} from {}", model_id, model_dir);
        return false;
    }

    {
        const std::lock_guard lock{mu_};
        rec_         = next;
        kind_        = kind;
        model_dir_   = std::string{model_dir};
        model_id_    = std::string{model_id};
        loaded_lang_ = eff_lang;
        model_loaded_.store(true, std::memory_order_release);
    }
    if (!eff_lang.empty()) {
        core::log::info("ASR", "Sherpa-ONNX ASR ready ({}, lang={}, threads={})",
                        model_id, eff_lang, cfg.model_config.num_threads);
    } else {
        core::log::info("ASR", "Sherpa-ONNX ASR ready ({}, threads={})", model_id, cfg.model_config.num_threads);
    }
    return true;
}

void SherpaAsrEngine::unload_model()
{
    const std::lock_guard load_lock{load_mu_};
    const void*           old = nullptr;
    {
        const std::lock_guard lock{mu_};
        model_loaded_.store(false, std::memory_order_release);
        old = std::exchange(rec_, nullptr);
        model_dir_.clear();
        model_id_.clear();
        loaded_lang_.clear();
        kind_ = SherpaAsrKind::unknown;
    }
    if (old != nullptr && g_sherpa.loaded) {
        g_sherpa.asr_destroy(static_cast<const SherpaOnnxOfflineRecognizer*>(old));
    }
}

std::string SherpaAsrEngine::loaded_model_path() const
{
    const std::lock_guard lock{mu_};
    return model_dir_;
}

std::string SherpaAsrEngine::runtime_backend_label() const
{
    if (loading_.load(std::memory_order_acquire)) { return "Loading ONNX..."; }
    if (!model_loaded_.load(std::memory_order_acquire)) { return "Unloaded"; }
    const std::lock_guard lock{mu_};
    switch (kind_) {
    case SherpaAsrKind::sense_voice: return "SenseVoice ONNX";
    case SherpaAsrKind::parakeet:    return "Parakeet ONNX";
    case SherpaAsrKind::moonshine:   return "Moonshine ONNX";
    case SherpaAsrKind::gigaam:      return "GigaAM ONNX";
    case SherpaAsrKind::unknown:
    default:                         return "Sherpa-ONNX";
    }
}

TranscribeResult SherpaAsrEngine::transcribe(const TranscribeRequest& req)
{
    TranscribeResult out;
    if (req.samples_16k.empty()) {
        out.error = "Empty audio buffer";
        return out;
    }

    const std::lock_guard lock{mu_};
    if (!g_sherpa.loaded || rec_ == nullptr) {
        out.error = "Sherpa-ONNX model not loaded";
        return out;
    }

    auto* rec = static_cast<const SherpaOnnxOfflineRecognizer*>(rec_);
    const auto t0 = std::chrono::steady_clock::now();

    const SherpaOnnxOfflineStream* st = g_sherpa.stream_create(rec);
    if (st == nullptr) {
        out.error = "SherpaOnnxCreateOfflineStream returned null";
        return out;
    }
    g_sherpa.stream_accept(st, 16000, req.samples_16k.data(), static_cast<int32_t>(req.samples_16k.size()));
    g_sherpa.stream_decode(rec, st);
    const SherpaOnnxOfflineRecognizerResult* r = g_sherpa.stream_result(st);

    const auto t1  = std::chrono::steady_clock::now();
    out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (r != nullptr) {
        if (r->text != nullptr) {
            out.text = std::string{core::text::trim(core::text::sanitize_utf8(r->text))};
        }
        if (r->lang != nullptr && r->lang[0] != '\0') {
            const std::string raw_lang_lo = core::text::to_lower_ascii(core::text::trim(r->lang));
            if (raw_lang_lo.find("nospeech") != std::string::npos) {
                out.avg_no_speech_prob = 1.0f;
            }
            out.detected_language = normalize_sherpa_lang_code(r->lang);
        }
        // SenseVoice event tag filter: if audio is pure BGM/Applause/Laughter with empty text, treat as non-speech.
        if (out.text.empty() && r->event != nullptr && r->event[0] != '\0') {
            out.avg_no_speech_prob = 1.0f;
        }
        g_sherpa.result_destroy(r);
    }
    g_sherpa.stream_destroy(st);

    if (out.detected_language.empty() && !req.language.empty() && req.language != "auto") {
        out.detected_language = std::string{req.language};
    }
    if (out.text.empty()) { out.avg_no_speech_prob = 1.0f; }
    out.ok = true;
    return out;
}

} // namespace vrctt::asr
