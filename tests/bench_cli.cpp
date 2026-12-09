#include "asr/hallucination_filter.hpp"
#include "asr/qwen_asr_engine.hpp"
#include "asr/sherpa_engine.hpp"
#include "asr/vad_segmenter.hpp"
#include "asr/whisper_engine.hpp"
#include "audio/flight_recorder.hpp"
#include "audio/noise_suppressor.hpp"
#include "audio/resampler.hpp"
#include "audio/sherpa_tts_engine.hpp"
#include "core/env.hpp"
#include "core/glossary.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/models.hpp"
#include "core/paths.hpp"
#include "core/settings.hpp"
#include "core/text.hpp"
#include "translate/google_translator.hpp"
#include "translate/llama_server_mgr.hpp"
#include "translate/openai_translator.hpp"
#include "translate/router.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace vrctt;

std::string read_text_file(const std::string& path)
{
    std::ifstream f(std::filesystem::path(core::text::widen(path)), std::ios::binary);
    if (!f) { return {}; }
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
    return s;
}

struct RawWavData {
    int                sample_rate{};
    int                channels{};
    std::vector<float> interleaved;
};

bool load_wav_raw(const std::string& path, RawWavData& out, std::string& err)
{
    std::ifstream f(std::filesystem::path(core::text::widen(path)), std::ios::binary);
    if (!f) {
        err = "Cannot open WAV: " + path;
        return false;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        err = "Invalid RIFF/WAVE header: " + path;
        return false;
    }

    auto rd16 = [&](std::size_t off) -> std::uint16_t {
        return static_cast<std::uint16_t>(bytes[off] | (bytes[off + 1] << 8));
    };
    auto rd32 = [&](std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(bytes[off]) |
               (static_cast<std::uint32_t>(bytes[off + 1]) << 8) |
               (static_cast<std::uint32_t>(bytes[off + 2]) << 16) |
               (static_cast<std::uint32_t>(bytes[off + 3]) << 24);
    };

    std::uint16_t audio_fmt = 0;
    std::uint16_t channels  = 0;
    std::uint32_t sr        = 0;
    std::uint16_t bps       = 0;
    std::size_t   data_off  = 0;
    std::size_t   data_len  = 0;

    std::size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const std::uint32_t csz = rd32(pos + 4);
        if (pos + 8 + csz > bytes.size()) { break; }
        if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0 && csz >= 16) {
            audio_fmt = rd16(pos + 8);
            channels  = rd16(pos + 10);
            sr        = rd32(pos + 12);
            bps       = rd16(pos + 22);
        } else if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
            data_off = pos + 8;
            data_len = csz;
        }
        pos += 8 + csz + (csz & 1u);
    }

    if (data_off == 0 || data_len == 0 || channels == 0 || sr == 0) {
        err = "Missing fmt/data chunk in WAV: " + path;
        return false;
    }

    out.sample_rate = static_cast<int>(sr);
    out.channels    = static_cast<int>(channels);
    out.interleaved.clear();

    if (audio_fmt == 1 && bps == 16) {
        const std::size_t total_samples = data_len / 2u;
        out.interleaved.resize(total_samples);
        for (std::size_t i = 0; i < total_samples; ++i) {
            const auto s       = static_cast<std::int16_t>(rd16(data_off + i * 2u));
            out.interleaved[i] = static_cast<float>(static_cast<double>(s) / 32768.0);
        }
    } else if (audio_fmt == 3 && bps == 32) {
        const std::size_t total_samples = data_len / 4u;
        out.interleaved.resize(total_samples);
        for (std::size_t i = 0; i < total_samples; ++i) {
            float v = 0.0f;
            std::memcpy(&v, bytes.data() + data_off + i * 4u, 4);
            out.interleaved[i] = std::isfinite(v) ? v : 0.0f;
        }
    } else {
        err = "Unsupported WAV format (fmt=" + std::to_string(audio_fmt) + ", bps=" + std::to_string(bps) + ")";
        return false;
    }
    return true;
}

double linear_to_dbfs(double v) noexcept
{
    if (v <= 1e-7) { return -140.0; }
    return 20.0 * std::log10(v);
}

bool load_wav_16k_mono(const std::string& path, std::vector<float>& out, std::string& err)
{
    RawWavData raw{};
    if (!load_wav_raw(path, raw, err)) { return false; }
    const std::size_t ch     = static_cast<std::size_t>(raw.channels);
    const std::size_t frames = raw.interleaved.size() / ch;
    std::vector<float> mono(frames);
    const float inv_ch = 1.0f / static_cast<float>(ch);
    for (std::size_t i = 0; i < frames; ++i) {
        float sum = 0.0f;
        for (std::size_t c = 0; c < ch; ++c) {
            sum += raw.interleaved[i * ch + c];
        }
        mono[i] = std::clamp(sum * inv_ch, -1.0f, 1.0f);
    }

    if (raw.sample_rate == 16000) {
        out = std::move(mono);
        return true;
    }

    audio::SincResampler resampler;
    resampler.configure(raw.sample_rate, 16000);
    out.clear();
    resampler.process(mono, out);
    return true;
}

core::TonePreset parse_tone(std::string_view s)
{
    if (s == "casual")  { return core::TonePreset::casual; }
    if (s == "polite")  { return core::TonePreset::polite; }
    if (s == "easy_ja") { return core::TonePreset::easy_ja; }
    return core::TonePreset::match;
}

int run_asr_bench(const std::string& model_id,
                  const std::string& wav_list_path,
                  bool               use_gpu,
                  int                threads,
                  int                beam_size,
                  bool               dyn_ctx,
                  int                port,
                  const std::string& sherpa_lang)
{
    core::ModelManager models;
    const auto*        entry = models.find(model_id);
    if (!entry) {
        std::cerr << "Unknown model ID: " << model_id << "\n";
        return 2;
    }
    if (!models.is_installed(model_id)) {
        std::cerr << "Model not installed: " << model_id << " (" << models.path_for_id(model_id) << ")\n";
        return 3;
    }

    const std::string list_txt = read_text_file(wav_list_path);
    const auto        list_j   = core::Json::parse(list_txt);
    if (!list_j || !list_j->is_array()) {
        std::cerr << "Invalid wav-list JSON: " << wav_list_path << "\n";
        return 4;
    }

    const bool is_qwen   = model_id.starts_with("qwen3-asr-");
    const bool is_sherpa = model_id.starts_with("sherpa-");

    asr::WhisperEngine   whisper;
    asr::QwenAsrEngine   qwen;
    asr::SherpaAsrEngine sherpa;

    std::string load_err;
    const auto  t_load0 = std::chrono::steady_clock::now();
    bool        loaded  = false;
    if (is_qwen) {
        loaded = qwen.load_model(models.llama_server_exe_path(),
                                 models.path_for_id(model_id),
                                 models.extra_path_for_id(model_id),
                                 use_gpu, port, &load_err, threads, -1, false, false);
    } else if (is_sherpa) {
        loaded = sherpa.load_model(models.sherpa_dll_path(),
                                   models.path_for_id(model_id),
                                   model_id, threads, &load_err,
                                   sherpa_lang.empty() ? std::string_view{"auto"} : std::string_view{sherpa_lang});
    } else {
        loaded = whisper.load_model(models.path_for_id(model_id), use_gpu, &load_err, "en", -1);
    }
    const auto   t_load1 = std::chrono::steady_clock::now();
    const double load_ms = std::chrono::duration<double, std::milli>(t_load1 - t_load0).count();

    core::Json root = core::Json::object();
    root.set("model_id", model_id);
    root.set("model_name", entry->name);
    root.set("use_gpu_requested", use_gpu);
    root.set("threads", threads);
    root.set("beam_size", beam_size);
    root.set("dynamic_audio_ctx", dyn_ctx);
    root.set("load_ms", load_ms);
    root.set("loaded", loaded);
    root.set("backend", is_qwen ? qwen.runtime_backend_label()
                                : (is_sherpa ? sherpa.runtime_backend_label() : whisper.runtime_backend_label()));
    if (!loaded) {
        root.set("load_error", load_err);
        std::cout << root.dump(true) << "\n";
        return 1;
    }

    core::Json results = core::Json::array();
    for (const auto& item : *list_j->as_array()) {
        const std::string clip_id  = item.find("id") ? std::string{item.find("id")->as_string()} : "";
        const std::string wav_path = item.find("wav") ? std::string{item.find("wav")->as_string()} : "";
        const std::string lang     = item.find("lang") ? std::string{item.find("lang")->as_string()} : "auto";
        const std::string ref      = item.find("ref") ? std::string{item.find("ref")->as_string()} : "";

        core::Json row = core::Json::object();
        row.set("id", clip_id);
        row.set("lang", lang);
        row.set("ref", ref);

        std::vector<float> pcm;
        std::string        werr;
        if (!load_wav_16k_mono(wav_path, pcm, werr)) {
            row.set("ok", false);
            row.set("error", werr);
            results.push(std::move(row));
            continue;
        }
        const double dur_s = static_cast<double>(pcm.size()) / 16000.0;
        row.set("duration_s", dur_s);

        asr::TranscribeRequest req{};
        req.samples_16k       = pcm;
        req.language          = lang;
        req.threads           = threads;
        req.beam_size         = beam_size;
        req.dynamic_audio_ctx = dyn_ctx;

        asr::TranscribeResult tr = is_qwen
            ? qwen.transcribe(req)
            : (is_sherpa ? sherpa.transcribe(req) : whisper.transcribe(0, req));
        const auto filt = asr::filter_asr_output(tr.text, tr.avg_no_speech_prob, {}, tr.avg_logprob);
        row.set("ok", tr.ok);
        row.set("elapsed_ms", tr.elapsed_ms);
        row.set("rtf", dur_s > 0.0 ? (tr.elapsed_ms / 1000.0) / dur_s : 0.0);
        row.set("text", tr.text);
        row.set("filtered_keep", filt.keep);
        row.set("filtered_text", filt.cleaned_text);
        row.set("detected_lang", tr.detected_language);
        row.set("avg_logprob", static_cast<double>(tr.avg_logprob));
        if (!tr.ok) { row.set("error", tr.error); }
        results.push(std::move(row));
    }

    root.set("results", std::move(results));
    if (is_qwen)        { qwen.unload_model(); }
    else if (is_sherpa) { sherpa.unload_model(); }
    else                { whisper.unload_model(); }

    std::cout << root.dump(true) << "\n";
    return 0;
}

int run_translate_bench(const std::string& model_id,
                        const std::string& cases_path,
                        bool               use_gpu,
                        int                gpu_layers,
                        int                threads,
                        bool               low_lag,
                        int                port,
                        bool               back_check,
                        bool               low_prio,
                        bool               reserve_cores,
                        const std::string& provider_mode)
{
    core::ModelManager models;
    const bool         is_local = (provider_mode.empty() || provider_mode == "local");
    const auto*        entry    = is_local ? models.find(model_id) : nullptr;
    if (is_local) {
        if (!entry) {
            std::cerr << "Unknown model ID: " << model_id << "\n";
            return 2;
        }
        if (!models.is_installed(model_id)) {
            std::cerr << "Model not installed: " << model_id << "\n";
            return 3;
        }
    }

    const std::string txt = read_text_file(cases_path);
    const auto        j   = core::Json::parse(txt);
    if (!j || !j->is_object()) {
        std::cerr << "Invalid cases JSON: " << cases_path << "\n";
        return 4;
    }

    core::Glossary glossary;
    if (const auto* garr = j->find("glossary"); garr && garr->is_array()) {
        for (const auto& ge : *garr->as_array()) {
            core::GlossaryEntry e;
            e.enabled  = true;
            e.source   = ge.find("source") ? std::string{ge.find("source")->as_string()} : "";
            e.target   = ge.find("target") ? std::string{ge.find("target")->as_string()} : "";
            e.src_lang = ge.find("src_lang") ? std::string{ge.find("src_lang")->as_string()} : "";
            e.dst_lang = ge.find("dst_lang") ? std::string{ge.find("dst_lang")->as_string()} : "";
            e.bidi     = ge.find("bidi") ? ge.find("bidi")->as_bool() : true;
            if (!e.source.empty() && !e.target.empty()) {
                glossary.entries.push_back(std::move(e));
            }
        }
    }

    translate::LlamaServerManager llama;
    core::EnvConfig               env = core::load_env(core::paths::resolve_env_file());
    double                        load_ms = 0.0;
    bool                          booted  = true;
    std::string                   boot_err;

    if (is_local) {
        translate::LlamaLaunchOptions lopts{};
        lopts.port                 = port;
        lopts.use_gpu              = use_gpu;
        lopts.gpu_layers           = gpu_layers;
        lopts.gpu_device           = -1;
        lopts.cpu_threads          = threads;
        lopts.context_size         = 2048;
        lopts.low_priority         = low_prio;
        lopts.reserve_vrchat_cores = reserve_cores;
        lopts.low_lag_microbatch   = low_lag;

        const auto t_load0 = std::chrono::steady_clock::now();
        booted             = llama.ensure_running(models.llama_server_exe_path(),
                                                  models.path_for_id(model_id), lopts, &boot_err);
        const auto t_load1 = std::chrono::steady_clock::now();
        load_ms            = std::chrono::duration<double, std::milli>(t_load1 - t_load0).count();
    }

    core::Json root = core::Json::object();
    root.set("provider", is_local ? "local" : provider_mode);
    root.set("model_id", model_id);
    root.set("model_name", entry ? entry->name : model_id);
    root.set("use_gpu", use_gpu);
    root.set("gpu_layers", use_gpu ? gpu_layers : 0);
    root.set("threads", threads);
    root.set("low_lag_microbatch", low_lag);
    root.set("back_check", back_check);
    root.set("low_priority", low_prio);
    root.set("reserve_cores", reserve_cores);
    root.set("load_ms", load_ms);
    root.set("loaded", booted);
    if (!booted) {
        root.set("load_error", boot_err);
        std::cout << root.dump(true) << "\n";
        return 1;
    }

    translate::EndpointSpec ep;
    if (is_local) {
        ep.name                 = "Local (" + model_id + ")";
        ep.base_url             = llama.endpoint_url();
        ep.model                = "local";
        ep.timeout_ms           = 45000;
        ep.plamo3_format        = model_id.starts_with("plamo-3-translate");
        ep.hymt15_format        = model_id.starts_with("hymt-") || model_id.starts_with("hymt3-");
        ep.llama_no_think       = model_id.starts_with("qwen3.5-") ||
                                  model_id.starts_with("qwen3-") ||
                                  model_id.starts_with("gemma-4-") ||
                                  model_id.starts_with("hymt3-");
        ep.try_disable_thinking = ep.llama_no_think;
        ep.compact_prompt       = !ep.plamo3_format && !ep.hymt15_format &&
                                  (model_id.find("0.8b") != std::string::npos ||
                                   model_id.find("1.8b") != std::string::npos ||
                                   model_id.find("-2b-") != std::string::npos ||
                                   model_id.starts_with("tiny-aya-"));
    } else if (provider_mode == "opencode") {
        ep.name                 = "OpenCode (" + (model_id.empty() ? env.opencode_model : model_id) + ")";
        ep.base_url             = env.opencode_base_url;
        ep.api_key              = env.opencode_api_key;
        ep.model                = model_id.empty() ? env.opencode_model : model_id;
        ep.timeout_ms           = 12000;
        ep.try_disable_thinking = true;
        ep.send_opencode_header = true;
    }

    if (is_local) {
        // Warmup call (1 short sentence) so JIT/KV-cache startup doesn't skew case #1.
        core::Settings warm_s;
        warm_s.my_language     = "en";
        warm_s.target_language = "ja";
        warm_s.show_back_check = false;
        translate::TranslationRequest wreq;
        wreq.dir         = core::UtteranceDirection::outgoing_ru_to_ja;
        wreq.source_text = "Hello!";
        (void)translate::run_openai_compat_translation(ep, wreq, warm_s, glossary);
    }

    core::Json results = core::Json::array();
    if (const auto* carr = j->find("cases"); carr && carr->is_array()) {
        for (const auto& c : *carr->as_array()) {
            const std::string cid  = c.find("id") ? std::string{c.find("id")->as_string()} : "";
            const std::string src  = c.find("src") ? std::string{c.find("src")->as_string()} : "en";
            const std::string dst  = c.find("dst") ? std::string{c.find("dst")->as_string()} : "ja";
            const std::string text = c.find("text") ? std::string{c.find("text")->as_string()} : "";
            const std::string tone = c.find("tone") ? std::string{c.find("tone")->as_string()} : "match";
            const std::string cat  = c.find("category") ? std::string{c.find("category")->as_string()} : "";

            core::Settings s;
            s.my_language     = src;
            s.target_language = dst;
            s.tone            = parse_tone(tone);
            s.show_back_check = back_check;

            translate::TranslationRequest req;
            req.dir         = core::UtteranceDirection::outgoing_ru_to_ja;
            req.source_text = text;

            translate::TranslationResult tr;
            if (provider_mode == "google") {
                tr = translate::run_google_free_translation(req, s, nullptr);
            } else {
                tr = translate::run_openai_compat_translation(ep, req, s, glossary);
            }

            core::Json row = core::Json::object();
            row.set("id", cid);
            row.set("category", cat);
            row.set("src", src);
            row.set("dst", dst);
            row.set("tone", tone);
            row.set("source", text);
            row.set("ok", tr.ok);
            row.set("elapsed_ms", tr.elapsed_ms);
            row.set("ttft_ms", tr.ttft_ms);
            row.set("line1_ms", tr.line1_ms);
            row.set("translation", tr.translation);
            if (!tr.reading_or_check.empty()) { row.set("check", tr.reading_or_check); }
            if (!tr.ok) { row.set("error", tr.error); }
            results.push(std::move(row));
        }
    }

    if (is_local) { llama.stop(); }
    root.set("results", std::move(results));
    std::cout << root.dump(true) << "\n";
    return 0;
}

int run_tts_bench(const std::string& model_id,
                  const std::string& cases_path,
                  int                threads,
                  int                flow_steps,
                  float              speed,
                  int                speaker_id,
                  const std::string& override_dir)
{
    core::ModelManager models;
    const auto*        entry = models.find(model_id);
    if (!entry) {
        std::cerr << "Unknown TTS model ID: " << model_id << "\n";
        return 2;
    }
    const std::string mdir = override_dir.empty() ? models.path_for_id(model_id) : override_dir;
    if (override_dir.empty() && !models.is_tts_runnable(model_id)) {
        std::cerr << "TTS model not runnable (installed=" << models.is_installed(model_id)
                  << ", sherpa_tts=" << models.sherpa_runtime_has_tts() << "): " << model_id << "\n";
        return 3;
    }

    const std::string txt = read_text_file(cases_path);
    const auto        j   = core::Json::parse(txt);
    if (!j || !j->is_array()) {
        std::cerr << "Invalid TTS cases JSON array: " << cases_path << "\n";
        return 4;
    }

    audio::SherpaTtsEngine tts;
    std::string            load_err;
    const auto             t_load0 = std::chrono::steady_clock::now();
    const bool             loaded  = tts.load_model(models.sherpa_dll_path(),
                                                    mdir,
                                                    model_id, threads, 0.2f, &load_err);
    const auto             t_load1 = std::chrono::steady_clock::now();
    const double           load_ms = std::chrono::duration<double, std::milli>(t_load1 - t_load0).count();

    core::Json root = core::Json::object();
    root.set("model_id", model_id);
    root.set("model_name", entry->name);
    root.set("threads", threads);
    root.set("flow_steps", flow_steps);
    root.set("speed", static_cast<double>(speed));
    root.set("speaker_id", speaker_id);
    root.set("load_ms", load_ms);
    root.set("loaded", loaded);
    root.set("sample_rate", tts.sample_rate());
    root.set("num_speakers", tts.num_speakers());
    if (!loaded) {
        root.set("load_error", load_err);
        std::cout << root.dump(true) << "\n";
        return 1;
    }

    core::Json results = core::Json::array();
    for (const auto& c : *j->as_array()) {
        const std::string cid  = c.find("id") ? std::string{c.find("id")->as_string()} : "";
        const std::string lang = c.find("lang") ? std::string{c.find("lang")->as_string()} : "en";
        const std::string text = c.find("text") ? std::string{c.find("text")->as_string()} : "";
        if (!entry->supports_language(lang)) { continue; }

        std::vector<std::int16_t> pcm;
        int                       sr = 0;
        std::string               err;
        audio::SherpaSynthStats   sstats{};
        const auto                t0 = std::chrono::steady_clock::now();
        const bool                ok = tts.synthesize(text, lang, speaker_id, speed, 0.2f, flow_steps,
                                                      {}, {}, pcm, sr, err, &sstats);
        const auto                t1 = std::chrono::steady_clock::now();
        const double              ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        double audio_s = (ok && sr > 0) ? (static_cast<double>(pcm.size()) / static_cast<double>(sr)) : 0.0;
        double sum_sq  = 0.0;
        double mean_dc = 0.0;
        int    peak    = 0;
        int    clipped = 0;
        for (std::int16_t s : pcm) {
            const int a = std::abs(static_cast<int>(s));
            if (a > peak) { peak = a; }
            if (a >= 32766) { ++clipped; }
            const double f = static_cast<double>(s) / 32768.0;
            sum_sq += f * f;
            mean_dc += f;
        }
        const double rms = pcm.empty() ? 0.0 : std::sqrt(sum_sq / static_cast<double>(pcm.size()));
        const double dc  = pcm.empty() ? 0.0 : std::abs(mean_dc / static_cast<double>(pcm.size()));

        core::Json row = core::Json::object();
        row.set("id", cid);
        row.set("lang", lang);
        row.set("chars", static_cast<double>(core::text::utf8_char_count(text)));
        row.set("ok", ok);
        row.set("elapsed_ms", ms);
        row.set("ttfa_ms", sstats.ttfa_ms);
        row.set("chunks", static_cast<double>(sstats.chunks));
        row.set("audio_s", audio_s);
        row.set("rtf", audio_s > 0.0 ? (ms / 1000.0) / audio_s : 0.0);
        row.set("rms", rms);
        row.set("peak", static_cast<double>(peak) / 32768.0);
        row.set("dc_offset", dc);
        row.set("clipped", static_cast<double>(clipped));
        if (!ok) { row.set("error", err); }
        results.push(std::move(row));
    }

    tts.unload_model();
    root.set("results", std::move(results));
    std::cout << root.dump(true) << "\n";
    return 0;
}

int run_vad_bench(const std::string& model_id, const std::string& wav_list_path, int threads)
{
    core::ModelManager models;
    if (!models.is_installed(model_id)) {
        std::cerr << "VAD/Denoiser model not installed: " << model_id << "\n";
        return 3;
    }

    const std::string list_txt = read_text_file(wav_list_path);
    const auto        list_j   = core::Json::parse(list_txt);
    if (!list_j || !list_j->is_array()) { return 4; }

    asr::WhisperEngine                     whisper;
    std::unique_ptr<asr::SileroVadInstance> silero;
    asr::SherpaTenVadInstance              ten;
    asr::SherpaGtcrnDenoiser               gtcrn;

    const auto t_load0 = std::chrono::steady_clock::now();
    bool       loaded  = false;
    if (model_id == "silero-vad-v6") {
        (void)whisper.ensure_dll_loaded(nullptr);
        silero = whisper.create_vad();
        loaded = silero && silero->load(models.path_for_id(model_id), threads);
    } else if (model_id == "ten-vad") {
        loaded = ten.load(models.sherpa_dll_path(), models.path_for_id(model_id), 0.45f, threads);
    } else if (model_id == "gtcrn-denoiser") {
        loaded = gtcrn.load(models.sherpa_dll_path(), models.path_for_id(model_id), threads);
    }
    const auto   t_load1 = std::chrono::steady_clock::now();
    const double load_ms = std::chrono::duration<double, std::milli>(t_load1 - t_load0).count();

    core::Json root = core::Json::object();
    root.set("model_id", model_id);
    root.set("threads", threads);
    root.set("load_ms", load_ms);
    root.set("loaded", loaded);
    if (!loaded) {
        std::cout << root.dump(true) << "\n";
        return 1;
    }

    core::Json results = core::Json::array();
    for (const auto& item : *list_j->as_array()) {
        const std::string clip_id  = item.find("id") ? std::string{item.find("id")->as_string()} : "";
        const std::string wav_path = item.find("wav") ? std::string{item.find("wav")->as_string()} : "";
        std::vector<float> pcm;
        std::string        werr;
        if (!load_wav_16k_mono(wav_path, pcm, werr)) { continue; }
        const double dur_s = static_cast<double>(pcm.size()) / 16000.0;

        const auto t0 = std::chrono::steady_clock::now();
        double     speech_ratio = 0.0;
        bool       ok           = false;
        if (model_id == "gtcrn-denoiser") {
            ok = gtcrn.denoise_inplace(pcm);
        } else {
            std::vector<float> probs;
            if (model_id == "silero-vad-v6") {
                silero->reset_state();
                ok = silero->evaluate(pcm, probs);
            } else {
                ten.reset_state();
                ok = ten.evaluate(pcm, probs);
            }
            if (ok && !probs.empty()) {
                int active = 0;
                for (float p : probs) { if (p >= 0.45f) { ++active; } }
                speech_ratio = static_cast<double>(active) / static_cast<double>(probs.size());
            }
        }
        const auto   t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        core::Json row = core::Json::object();
        row.set("id", clip_id);
        row.set("duration_s", dur_s);
        row.set("ok", ok);
        row.set("elapsed_ms", ms);
        row.set("rtf", dur_s > 0.0 ? (ms / 1000.0) / dur_s : 0.0);
        row.set("speech_ratio", speech_ratio);
        results.push(std::move(row));
    }

    root.set("results", std::move(results));
    std::cout << root.dump(true) << "\n";
    return 0;
}

int run_concurrent_bench(const std::string& asr_model_id,
                         const std::string& tts_model_id,
                         const std::string& wav_path,
                         int                asr_threads,
                         int                tts_threads,
                         int                tts_steps,
                         int                iters)
{
    core::ModelManager models;
    std::vector<float> pcm;
    std::string        werr;
    if (!load_wav_16k_mono(wav_path, pcm, werr)) {
        std::cerr << werr << "\n";
        return 4;
    }

    const bool is_sherpa_asr = asr_model_id.starts_with("sherpa-");
    asr::SherpaAsrEngine sherpa_asr;
    asr::WhisperEngine   whisper_asr;
    audio::SherpaTtsEngine tts;

    std::string err;
    bool asr_ok = is_sherpa_asr
        ? sherpa_asr.load_model(models.sherpa_dll_path(), models.path_for_id(asr_model_id), asr_model_id, asr_threads, &err, "ru")
        : whisper_asr.load_model(models.path_for_id(asr_model_id), true, &err, "ru", -1);
    bool tts_ok = tts.load_model(models.sherpa_dll_path(), models.path_for_id(tts_model_id), tts_model_id, tts_threads, 0.2f, &err);
    if (!asr_ok || !tts_ok) {
        std::cerr << "Load failed: " << err << "\n";
        return 1;
    }

    auto run_one_asr = [&]() -> double {
        asr::TranscribeRequest req{};
        req.samples_16k = pcm;
        req.language    = "ru";
        req.threads     = asr_threads;
        req.beam_size   = 1;
        req.dynamic_audio_ctx = true;
        auto r = is_sherpa_asr ? sherpa_asr.transcribe(req) : whisper_asr.transcribe(0, req);
        return r.elapsed_ms;
    };

    const std::string tts_lang = (tts_model_id.find("zh") != std::string::npos) ? "zh" : "ko";
    const std::string tts_text = (tts_lang == "zh")
        ? "你好！我刚刚进这个世界，麦克风听得清楚吗？我们待会儿去拍几张照片吧。"
        : "안녕! 방금 이 월드에 들어왔는데 마이크 잘 들려? 우리 이따가 사진 좀 찍자.";

    auto run_one_tts = [&]() -> double {
        std::vector<std::int16_t> out;
        int sr = 0;
        std::string terr;
        const auto t0 = std::chrono::steady_clock::now();
        (void)tts.synthesize(tts_text, tts_lang, 0, 1.0f, 0.2f, tts_steps, {}, {}, out, sr, terr);
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };

    // Warmup
    (void)run_one_asr();
    (void)run_one_tts();

    // Solo baseline
    double asr_solo = 0.0, tts_solo = 0.0;
    for (int i = 0; i < iters; ++i) { asr_solo += run_one_asr(); }
    for (int i = 0; i < iters; ++i) { tts_solo += run_one_tts(); }
    asr_solo /= std::max(1, iters);
    tts_solo /= std::max(1, iters);

    // Concurrent: continuous TTS load while measuring ASR, and vice versa
    std::atomic<bool> stop_bg{false};
    std::thread bg_tts([&] {
        while (!stop_bg.load(std::memory_order_acquire)) {
            (void)run_one_tts();
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    double asr_under_tts = 0.0;
    for (int i = 0; i < iters; ++i) { asr_under_tts += run_one_asr(); }
    stop_bg.store(true, std::memory_order_release);
    bg_tts.join();
    asr_under_tts /= std::max(1, iters);

    stop_bg.store(false, std::memory_order_release);
    std::thread bg_asr([&] {
        while (!stop_bg.load(std::memory_order_acquire)) {
            (void)run_one_asr();
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    double tts_under_asr = 0.0;
    for (int i = 0; i < iters; ++i) { tts_under_asr += run_one_tts(); }
    stop_bg.store(true, std::memory_order_release);
    bg_asr.join();
    tts_under_asr /= std::max(1, iters);

    core::Json root = core::Json::object();
    root.set("asr_model", asr_model_id);
    root.set("tts_model", tts_model_id);
    root.set("asr_threads", asr_threads);
    root.set("tts_threads", tts_threads);
    root.set("tts_steps", tts_steps);
    root.set("asr_solo_ms", asr_solo);
    root.set("asr_under_tts_ms", asr_under_tts);
    root.set("asr_slowdown_x", asr_solo > 0.0 ? asr_under_tts / asr_solo : 1.0);
    root.set("tts_solo_ms", tts_solo);
    root.set("tts_under_asr_ms", tts_under_asr);
    root.set("tts_slowdown_x", tts_solo > 0.0 ? tts_under_asr / tts_solo : 1.0);
    std::cout << root.dump(true) << "\n";
    return 0;
}

struct PipelineBenchOpts {
    std::string input_path;
    std::string vad_id{"silero-vad-v6"};
    std::string asr_model_id{"none"}; // "none" = fast DSP+VAD-only sweep
    std::string default_lang{"auto"};
    bool        use_gpu{true};
    int         threads{6};
    int         beam_size{1};
    bool        dyn_ctx{true};
    int         port{18897};
    float       gain{1.2f};
    int         ns_level{0}; // 0=Off, 1=HPF 85Hz, 2=Standard Wiener, 3=Strong Wiener
    int         center_focus{0}; // 0=Off, 1=Gentle, 2=Focused (STFT Stereo Center-Focus)
    bool        use_agc{false};
    bool        use_gtcrn{false};
    float       vad_threshold{0.38f};
    int         min_silence_ms{580};
    int         min_speech_ms{180};
    int         soft_split_ms{4600};
    int         max_speech_ms{9500};
    bool        adaptive_endpoint{false};
    bool        lock_script{true};
};

int run_pipeline_bench(const PipelineBenchOpts& opt)
{
    core::ModelManager models;

    // Parse input: either a JSON manifest array OR a single WAV file path
    core::Json manifest = core::Json::array();
    if (opt.input_path.ends_with(".wav") || opt.input_path.ends_with(".WAV")) {
        core::Json item = core::Json::object();
        item.set("id", core::text::narrow(std::filesystem::path{core::text::widen(opt.input_path)}.stem().wstring()));
        item.set("wav", opt.input_path);
        item.set("lang", opt.default_lang);
        item.set("expect_speech", true);
        manifest.push(std::move(item));
    } else {
        const std::string txt = read_text_file(opt.input_path);
        const auto        j   = core::Json::parse(txt);
        if (!j || !j->is_array()) {
            std::cerr << "Invalid pipeline manifest JSON (expected array or .wav): " << opt.input_path << "\n";
            return 4;
        }
        manifest = *j;
    }

    // 1. Load VAD engine (Silero v6 or TEN VAD)
    asr::WhisperEngine                      vad_host_whisper;
    std::unique_ptr<asr::SileroVadInstance> silero_vad;
    asr::SherpaTenVadInstance               ten_vad;
    bool                                    vad_loaded = false;
    if (opt.vad_id == "ten-vad") {
        if (!models.is_installed("ten-vad")) {
            std::cerr << "TEN VAD not installed\n";
            return 3;
        }
        vad_loaded = ten_vad.load(models.sherpa_dll_path(), models.path_for_id("ten-vad"), opt.vad_threshold, 1);
    } else {
        if (!models.is_installed("silero-vad-v6")) {
            std::cerr << "Silero VAD v6 not installed\n";
            return 3;
        }
        (void)vad_host_whisper.ensure_dll_loaded(nullptr);
        silero_vad = vad_host_whisper.create_vad();
        vad_loaded = silero_vad && silero_vad->load(models.path_for_id("silero-vad-v6"), 1);
    }

    // 2. Optional GTCRN denoiser
    asr::SherpaGtcrnDenoiser gtcrn;
    bool                     gtcrn_loaded = false;
    if (opt.use_gtcrn && models.is_installed("gtcrn-denoiser")) {
        gtcrn_loaded = gtcrn.load(models.sherpa_dll_path(), models.path_for_id("gtcrn-denoiser"), 1);
    }

    // 3. Optional ASR engine (skip when --model none)
    const bool           want_asr  = !opt.asr_model_id.empty() && opt.asr_model_id != "none";
    const bool           is_qwen   = opt.asr_model_id.starts_with("qwen3-asr-");
    const bool           is_sherpa = opt.asr_model_id.starts_with("sherpa-");
    asr::WhisperEngine   whisper;
    asr::QwenAsrEngine   qwen;
    asr::SherpaAsrEngine sherpa;
    bool                 asr_loaded = false;
    std::string          asr_err;

    if (want_asr) {
        if (!models.is_installed(opt.asr_model_id)) {
            std::cerr << "ASR model not installed: " << opt.asr_model_id << "\n";
            return 3;
        }
        if (is_qwen) {
            asr_loaded = qwen.load_model(models.llama_server_exe_path(),
                                         models.path_for_id(opt.asr_model_id),
                                         models.extra_path_for_id(opt.asr_model_id),
                                         opt.use_gpu, opt.port, &asr_err, opt.threads, -1, false, false);
        } else if (is_sherpa) {
            asr_loaded = sherpa.load_model(models.sherpa_dll_path(),
                                           models.path_for_id(opt.asr_model_id),
                                           opt.asr_model_id, opt.threads, &asr_err,
                                           opt.default_lang.empty() ? std::string_view{"auto"} : std::string_view{opt.default_lang});
        } else {
            asr_loaded = whisper.load_model(models.path_for_id(opt.asr_model_id), opt.use_gpu, &asr_err, "en", -1);
        }
    }

    const core::Glossary glossary = core::Glossary::defaults();

    core::Json root = core::Json::object();
    root.set("mode", "pipeline");
    root.set("vad_id", opt.vad_id);
    root.set("vad_loaded", vad_loaded);
    root.set("asr_model_id", opt.asr_model_id);
    root.set("asr_loaded", asr_loaded);
    if (!asr_err.empty()) { root.set("asr_load_error", asr_err); }
    root.set("gtcrn_loaded", gtcrn_loaded);
    root.set("gain", static_cast<double>(opt.gain));
    root.set("ns_level", opt.ns_level);
    root.set("use_agc", opt.use_agc);
    root.set("vad_threshold", static_cast<double>(opt.vad_threshold));
    root.set("min_silence_ms", opt.min_silence_ms);
    root.set("min_speech_ms", opt.min_speech_ms);
    root.set("soft_split_ms", opt.soft_split_ms);
    root.set("max_speech_ms", opt.max_speech_ms);
    root.set("adaptive_endpoint", opt.adaptive_endpoint);

    if (!vad_loaded || (want_asr && !asr_loaded)) {
        std::cout << root.dump(true) << "\n";
        return 1;
    }

    core::Json results = core::Json::array();
    double     total_audio_s        = 0.0;
    double     non_speech_audio_s   = 0.0;
    int        speech_clips_total   = 0;
    int        speech_clips_hit     = 0;
    int        non_speech_triggers  = 0;
    int        non_speech_kept      = 0;
    int        total_utterances     = 0;
    int        total_kept           = 0;
    int        total_filtered       = 0;

    for (const auto& item : *manifest.as_array()) {
        const std::string clip_id  = item.find("id") ? std::string{item.find("id")->as_string()} : "";
        const std::string wav_path = item.find("wav") ? std::string{item.find("wav")->as_string()} : "";
        const std::string lang     = item.find("lang") && !item.find("lang")->as_string().empty()
            ? std::string{item.find("lang")->as_string()}
            : opt.default_lang;
        const std::string ref      = item.find("ref") ? std::string{item.find("ref")->as_string()} : "";
        const std::string tag      = item.find("tag") ? std::string{item.find("tag")->as_string()} : "";
        bool expect_speech         = true;
        if (const auto* es = item.find("expect_speech")) {
            expect_speech = es->as_bool(true);
        } else if (tag == "music_only" || tag == "noise_only" || tag == "silence") {
            expect_speech = false;
        }

        core::Json row = core::Json::object();
        row.set("id", clip_id);
        row.set("wav", wav_path);
        row.set("lang", lang);
        row.set("tag", tag);
        row.set("ref", ref);
        row.set("expect_speech", expect_speech);

        RawWavData  raw{};
        std::string werr;
        if (!load_wav_raw(wav_path, raw, werr)) {
            row.set("ok", false);
            row.set("error", werr);
            results.push(std::move(row));
            continue;
        }

        const std::size_t ch           = static_cast<std::size_t>(raw.channels);
        const std::size_t total_frames = raw.interleaved.size() / ch;
        const double      dur_s        = static_cast<double>(total_frames) / static_cast<double>(raw.sample_rate);
        total_audio_s += dur_s;
        if (expect_speech) { ++speech_clips_total; }
        else { non_speech_audio_s += dur_s; }

        // Acoustic diagnostics on raw pre-gain audio (32 ms frames)
        const std::size_t diag_hop = static_cast<std::size_t>(std::max(1, (raw.sample_rate * 32) / 1000));
        std::vector<double> frame_rms_db;
        std::vector<float>  stereo_corrs;
        double              overall_sq   = 0.0;
        double              overall_peak = 0.0;
        for (std::size_t pos = 0; pos < total_frames; pos += diag_hop) {
            const std::size_t n = std::min(diag_hop, total_frames - pos);
            double fsq = 0.0;
            for (std::size_t f = 0; f < n; ++f) {
                double m = 0.0;
                for (std::size_t c = 0; c < ch; ++c) {
                    const double v = static_cast<double>(raw.interleaved[(pos + f) * ch + c]);
                    m += v;
                    const double a = std::abs(v);
                    if (a > overall_peak) { overall_peak = a; }
                }
                m /= static_cast<double>(ch);
                fsq += m * m;
                overall_sq += m * m;
            }
            const double frms = std::sqrt(fsq / static_cast<double>(n));
            frame_rms_db.push_back(linear_to_dbfs(frms));
            if (raw.channels >= 2 && frms > 1e-4) {
                const std::span<const float> slice{
                    raw.interleaved.data() + pos * ch, n * ch};
                stereo_corrs.push_back(audio::compute_stereo_correlation(slice, raw.channels));
            }
        }
        const double overall_rms = total_frames > 0 ? std::sqrt(overall_sq / static_cast<double>(total_frames)) : 0.0;
        std::sort(frame_rms_db.begin(), frame_rms_db.end());
        const double p10_db = frame_rms_db.empty() ? -140.0 : frame_rms_db[frame_rms_db.size() / 10];
        const double p95_db = frame_rms_db.empty() ? -140.0 : frame_rms_db[(frame_rms_db.size() * 95) / 100];
        double       sc_mean = 1.0;
        double       sc_p25  = 1.0;
        if (!stereo_corrs.empty()) {
            double ssum = 0.0;
            for (float v : stereo_corrs) { ssum += static_cast<double>(v); }
            sc_mean = ssum / static_cast<double>(stereo_corrs.size());
            std::sort(stereo_corrs.begin(), stereo_corrs.end());
            sc_p25 = static_cast<double>(stereo_corrs[stereo_corrs.size() / 4]);
        }

        // Streaming replay through exact VRC-RTT chain (20 ms chunks)
        audio::SincResampler     resampler;
        audio::HighPassFilter    hpf;
        audio::NoiseSuppressor   ns;
        audio::StreamingAgc      agc;
        audio::StereoCenterFocus cf;
        asr::VadSegmenter        seg;

        resampler.configure(raw.sample_rate, 16000);
        hpf.configure(16000.0f, 80.0f);
        ns.set_level(static_cast<audio::NoiseSuppressionLevel>(std::clamp(opt.ns_level, 0, 3)));
        agc.configure(0.095f, 10.0f);
        cf.set_level(opt.center_focus);

        asr::VadParams vp{};
        vp.threshold         = opt.vad_threshold;
        vp.min_speech_ms     = opt.min_speech_ms;
        vp.min_silence_ms    = opt.min_silence_ms;
        vp.soft_split_ms     = opt.soft_split_ms;
        vp.soft_silence_ms   = 160;
        vp.max_speech_ms     = opt.max_speech_ms;
        vp.adaptive_endpoint = opt.adaptive_endpoint;
        vp.emit_partials     = false;

        struct SegRecord {
            double             start_s{};
            double             end_s{};
            std::vector<float> audio_16k;
        };
        std::vector<SegRecord> segments;
        double                 cur_time_s      = 0.0;
        double                 cur_seg_start_s = 0.0;
        std::size_t            vad_total_wins  = 0;
        std::size_t            vad_active_wins = 0;

        seg.configure(vp, {
            .evaluate_probs = [&](std::span<const float> s, std::vector<float>& probs) {
                if (opt.vad_id == "ten-vad") {
                    (void)ten_vad.evaluate(s, probs);
                } else {
                    (void)silero_vad->evaluate(s, probs);
                }
                for (float pr : probs) {
                    ++vad_total_wins;
                    if (pr >= opt.vad_threshold) { ++vad_active_wins; }
                }
            },
            .reset_vad_state = [&] {
                if (opt.vad_id == "ten-vad") { ten_vad.reset_state(); }
                else { silero_vad->reset_state(); }
            },
            .on_speech_start = [&] {
                cur_seg_start_s = std::max(0.0, cur_time_s - static_cast<double>(vp.pre_roll_ms) / 1000.0);
            },
            .on_partial_audio = {},
            .on_utterance_complete = [&](std::vector<float> u) {
                segments.push_back({cur_seg_start_s, cur_time_s, std::move(u)});
                cur_seg_start_s = cur_time_s;
            },
        });

        const auto        t_dsp0    = std::chrono::steady_clock::now();
        const std::size_t chunk_f   = static_cast<std::size_t>(std::max(1, (raw.sample_rate * 20) / 1000));
        const float       inv_ch    = 1.0f / static_cast<float>(ch);
        std::vector<float> mono_in;
        std::vector<float> mono_16k;
        std::vector<float> ns_out;
        mono_in.reserve(chunk_f);

        for (std::size_t pos = 0; pos < total_frames; pos += chunk_f) {
            const std::size_t n = std::min(chunk_f, total_frames - pos);
            if (opt.center_focus > 0 && raw.channels >= 2) {
                const std::span<const float> slice{raw.interleaved.data() + pos * ch, n * ch};
                cf.process_stereo_to_mono(slice, raw.channels, opt.gain, mono_in);
            } else {
                mono_in.resize(n);
                for (std::size_t f = 0; f < n; ++f) {
                    float sum = 0.0f;
                    for (std::size_t c = 0; c < ch; ++c) {
                        sum += raw.interleaved[(pos + f) * ch + c];
                    }
                    mono_in[f] = std::clamp(sum * inv_ch * opt.gain, -1.0f, 1.0f);
                }
            }
            cur_time_s = static_cast<double>(pos + n) / static_cast<double>(raw.sample_rate);
            mono_16k.clear();
            resampler.process(mono_in, mono_16k);
            if (!mono_16k.empty()) {
                hpf.process_inplace(mono_16k);
                ns.process(mono_16k, ns_out);
                if (!ns_out.empty()) {
                    if (opt.use_agc) {
                        agc.process_inplace(ns_out);
                    }
                    seg.push_samples(ns_out);
                }
            }
        }
        seg.flush();
        const auto   t_dsp1     = std::chrono::steady_clock::now();
        const double dsp_vad_ms = std::chrono::duration<double, std::milli>(t_dsp1 - t_dsp0).count();

        // Run optional GTCRN + ASR + Hallucination Filter on each detected utterance
        core::Json  utts_j = core::Json::array();
        std::string combined_text;
        double      asr_total_ms = 0.0;
        int         kept_cnt     = 0;
        int         filt_cnt     = 0;

        for (auto& srec : segments) {
            core::Json uj = core::Json::object();
            uj.set("start_s", srec.start_s);
            uj.set("end_s", srec.end_s);
            uj.set("audio_s", static_cast<double>(srec.audio_16k.size()) / 16000.0);

            if (opt.use_gtcrn && gtcrn_loaded) {
                (void)gtcrn.denoise_inplace(srec.audio_16k);
            }

            if (want_asr) {
                asr::TranscribeRequest req{};
                req.samples_16k       = srec.audio_16k;
                req.language          = lang;
                req.threads           = opt.threads;
                req.beam_size         = opt.beam_size;
                req.dynamic_audio_ctx = opt.dyn_ctx;
                if (lang != "auto" && !lang.empty()) {
                    req.initial_prompt = core::find_language(lang).asr_hint;
                }

                const asr::TranscribeResult res = is_qwen
                    ? qwen.transcribe(req)
                    : (is_sherpa ? sherpa.transcribe(req) : whisper.transcribe(0, req));
                asr_total_ms += res.elapsed_ms;
                uj.set("asr_ms", res.elapsed_ms);
                uj.set("raw_text", res.text);
                uj.set("no_speech_prob", static_cast<double>(res.avg_no_speech_prob));

                if (!res.ok) {
                    uj.set("kept", false);
                    uj.set("reject_reason", "asr_error: " + res.error);
                    ++filt_cnt;
                } else {
                    const auto fd = asr::filter_asr_output(
                        res.text, res.avg_no_speech_prob, glossary.blocked_hallucinations, res.avg_logprob);
                    bool        keep   = fd.keep;
                    std::string reason = fd.reject_reason;
                    if (keep && opt.lock_script && lang != "auto" && !lang.empty() &&
                        !asr::matches_locked_asr_script(fd.cleaned_text, lang)) {
                        keep   = false;
                        reason = "locked_script_mismatch";
                    }
                    uj.set("kept", keep);
                    if (!reason.empty()) { uj.set("reject_reason", reason); }
                    if (keep) {
                        const std::string cleaned = core::normalize_asr_text(fd.cleaned_text, lang, glossary);
                        uj.set("cleaned_text", cleaned);
                        if (!combined_text.empty()) { combined_text.push_back(' '); }
                        combined_text += cleaned;
                        ++kept_cnt;
                    } else {
                        ++filt_cnt;
                    }
                }
            } else {
                // DSP+VAD-only sweep mode: every VAD segment counts as kept
                uj.set("kept", true);
                ++kept_cnt;
            }
            utts_j.push(std::move(uj));
        }

        total_utterances += static_cast<int>(segments.size());
        total_kept += kept_cnt;
        total_filtered += filt_cnt;
        if (expect_speech && kept_cnt > 0) { ++speech_clips_hit; }
        if (!expect_speech) {
            non_speech_triggers += static_cast<int>(segments.size());
            non_speech_kept += kept_cnt;
        }

        row.set("ok", true);
        row.set("sample_rate", raw.sample_rate);
        row.set("channels", raw.channels);
        row.set("duration_s", dur_s);
        row.set("raw_rms_dbfs", linear_to_dbfs(overall_rms));
        row.set("raw_peak_dbfs", linear_to_dbfs(overall_peak));
        row.set("noise_floor_p10_dbfs", p10_db);
        row.set("speech_peak_p95_dbfs", p95_db);
        row.set("est_snr_db", p95_db - p10_db);
        row.set("stereo_corr_mean", sc_mean);
        row.set("stereo_corr_p25", sc_p25);
        row.set("vad_speech_ratio", vad_total_wins > 0
            ? static_cast<double>(vad_active_wins) / static_cast<double>(vad_total_wins)
            : 0.0);
        row.set("dsp_vad_ms", dsp_vad_ms);
        row.set("dsp_vad_rtf", dur_s > 0.0 ? (dsp_vad_ms / 1000.0) / dur_s : 0.0);
        row.set("asr_total_ms", asr_total_ms);
        row.set("utterances_detected", static_cast<int>(segments.size()));
        row.set("utterances_kept", kept_cnt);
        row.set("utterances_filtered", filt_cnt);
        row.set("combined_text", combined_text);
        row.set("utterances", std::move(utts_j));
        results.push(std::move(row));
    }

    core::Json summary = core::Json::object();
    summary.set("clips_total", static_cast<int>(manifest.as_array()->size()));
    summary.set("total_audio_s", total_audio_s);
    summary.set("speech_clips_total", speech_clips_total);
    summary.set("speech_clips_hit", speech_clips_hit);
    summary.set("speech_recall", speech_clips_total > 0
        ? static_cast<double>(speech_clips_hit) / static_cast<double>(speech_clips_total)
        : 1.0);
    summary.set("non_speech_audio_s", non_speech_audio_s);
    summary.set("non_speech_vad_triggers", non_speech_triggers);
    summary.set("non_speech_kept_hallucinations", non_speech_kept);
    summary.set("false_triggers_per_hour", non_speech_audio_s > 0.0
        ? static_cast<double>(non_speech_kept) * (3600.0 / non_speech_audio_s)
        : 0.0);
    summary.set("total_utterances_detected", total_utterances);
    summary.set("total_utterances_kept", total_kept);
    summary.set("total_utterances_filtered", total_filtered);

    root.set("summary", std::move(summary));
    root.set("results", std::move(results));
    std::cout << root.dump(true) << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    ::SetConsoleOutputCP(CP_UTF8);

    std::string mode;
    std::string model_id;
    std::string model2_id;
    std::string model_dir;
    std::string input_path;
    std::string lang;
    std::string provider;
    bool        use_gpu       = true;
    int         gpu_layers    = 99;
    int         threads       = 6;
    int         threads2      = 2;
    int         beam_size     = 1;
    bool        dyn_ctx       = true;
    bool        low_lag       = true;
    bool        back_check    = false;
    bool        low_prio      = false;
    bool        reserve_cores = false;
    int         port          = 18891;
    int         steps         = 5;
    int         sid           = 0;
    int         iters         = 5;
    float       speed         = 1.0f;
    // Pipeline replay flags
    std::string vad_id        = "silero-vad-v6";
    float       gain          = 1.2f;
    int         ns_level      = 0;
    int         center_focus  = 0;
    bool        use_agc       = false;
    bool        use_gtcrn     = false;
    float       vad_threshold = 0.38f;
    int         min_silence   = 580;
    int         min_speech    = 180;
    int         soft_split    = 4600;
    int         max_speech    = 9500;
    bool        adaptive_ep   = false;
    bool        lock_script   = true;

    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string_view k{argv[i]};
        const std::string      v{argv[i + 1]};
        if (k == "--mode")         { mode = v; }
        else if (k == "--model")   { model_id = v; }
        else if (k == "--model2")  { model2_id = v; }
        else if (k == "--model-dir"){ model_dir = v; }
        else if (k == "--input")   { input_path = v; }
        else if (k == "--lang")    { lang = v; }
        else if (k == "--provider"){ provider = v; }
        else if (k == "--gpu")     { use_gpu = (v != "0" && v != "false"); }
        else if (k == "--ngl")     { gpu_layers = std::atoi(v.c_str()); }
        else if (k == "--threads") { threads = std::atoi(v.c_str()); }
        else if (k == "--threads2"){ threads2 = std::atoi(v.c_str()); }
        else if (k == "--beam")    { beam_size = std::atoi(v.c_str()); }
        else if (k == "--dynctx")  { dyn_ctx = (v != "0" && v != "false"); }
        else if (k == "--lowlag")  { low_lag = (v != "0" && v != "false"); }
        else if (k == "--backcheck"){ back_check = (v != "0" && v != "false"); }
        else if (k == "--lowprio") { low_prio = (v != "0" && v != "false"); }
        else if (k == "--reserve") { reserve_cores = (v != "0" && v != "false"); }
        else if (k == "--port")    { port = std::atoi(v.c_str()); }
        else if (k == "--steps")   { steps = std::atoi(v.c_str()); }
        else if (k == "--sid")     { sid = std::atoi(v.c_str()); }
        else if (k == "--iters")   { iters = std::atoi(v.c_str()); }
        else if (k == "--speed")   { speed = std::strtof(v.c_str(), nullptr); }
        else if (k == "--vad")     { vad_id = v; }
        else if (k == "--gain")    { gain = std::strtof(v.c_str(), nullptr); }
        else if (k == "--ns-level"){ ns_level = std::atoi(v.c_str()); }
        else if (k == "--center-focus"){ center_focus = std::atoi(v.c_str()); }
        else if (k == "--agc")     { use_agc = (v != "0" && v != "false"); }
        else if (k == "--gtcrn")   { use_gtcrn = (v != "0" && v != "false"); }
        else if (k == "--vad-thresh"){ vad_threshold = std::strtof(v.c_str(), nullptr); }
        else if (k == "--min-silence"){ min_silence = std::atoi(v.c_str()); }
        else if (k == "--min-speech"){ min_speech = std::atoi(v.c_str()); }
        else if (k == "--soft-split"){ soft_split = std::atoi(v.c_str()); }
        else if (k == "--max-speech"){ max_speech = std::atoi(v.c_str()); }
        else if (k == "--adaptive"){ adaptive_ep = (v != "0" && v != "false"); }
        else if (k == "--lock-script"){ lock_script = (v != "0" && v != "false"); }
    }

    if (mode == "asr") {
        return run_asr_bench(model_id, input_path, use_gpu, threads, beam_size, dyn_ctx, port, lang);
    }
    if (mode == "translate") {
        return run_translate_bench(model_id, input_path, use_gpu, gpu_layers, threads, low_lag, port,
                                   back_check, low_prio, reserve_cores, provider);
    }
    if (mode == "tts") {
        return run_tts_bench(model_id, input_path, threads, steps, speed, sid, model_dir);
    }
    if (mode == "vad") {
        return run_vad_bench(model_id, input_path, threads);
    }
    if (mode == "concurrent") {
        return run_concurrent_bench(model_id, model2_id, input_path, threads, threads2, steps, iters);
    }
    if (mode == "pipeline") {
        PipelineBenchOpts popts{};
        popts.input_path        = input_path;
        popts.vad_id            = vad_id;
        popts.asr_model_id      = model_id.empty() ? "none" : model_id;
        popts.default_lang      = lang.empty() ? "auto" : lang;
        popts.use_gpu           = use_gpu;
        popts.threads           = threads;
        popts.beam_size         = beam_size;
        popts.dyn_ctx           = dyn_ctx;
        popts.port              = port;
        popts.gain              = gain;
        popts.ns_level          = ns_level;
        popts.center_focus      = center_focus;
        popts.use_agc           = use_agc;
        popts.use_gtcrn         = use_gtcrn;
        popts.vad_threshold     = vad_threshold;
        popts.min_silence_ms    = min_silence;
        popts.min_speech_ms     = min_speech;
        popts.soft_split_ms     = soft_split;
        popts.max_speech_ms     = max_speech;
        popts.adaptive_endpoint = adaptive_ep;
        popts.lock_script       = lock_script;
        return run_pipeline_bench(popts);
    }

    std::cerr << "Usage:\n"
              << "  vrc_rtt_bench --mode asr --model <id> --input <wavs.json> [--gpu 0|1] [--threads N] [--beam 1|2] [--dynctx 0|1] [--lang auto|ja|...]\n"
              << "  vrc_rtt_bench --mode translate --model <id> --input <cases.json> [--provider local|google|opencode] [--gpu 0|1] [--ngl 99] [--threads N] [--lowlag 0|1] [--backcheck 0|1]\n"
              << "  vrc_rtt_bench --mode tts --model <id> --input <tts_cases.json> [--threads N] [--steps N] [--speed 1.0] [--sid 0]\n"
              << "  vrc_rtt_bench --mode vad --model <silero-vad-v6|ten-vad|gtcrn-denoiser> --input <wavs.json> [--threads N]\n"
              << "  vrc_rtt_bench --mode concurrent --model <asr_id> --model2 <tts_id> --input <wav> [--threads N] [--threads2 N] [--steps N]\n"
              << "  vrc_rtt_bench --mode pipeline --input <manifest.json|clip.wav> [--vad silero-vad-v6|ten-vad] [--model none|<asr_id>] [--gain 1.2] [--ns-level 0..3] [--gtcrn 0|1] [--vad-thresh 0.38] [--min-silence 580] [--adaptive 0|1]\n";
    return 1;
}
