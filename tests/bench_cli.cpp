#include "asr/qwen_asr_engine.hpp"
#include "asr/sherpa_engine.hpp"
#include "asr/whisper_engine.hpp"
#include "core/glossary.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/models.hpp"
#include "core/paths.hpp"
#include "core/settings.hpp"
#include "core/text.hpp"
#include "translate/llama_server_mgr.hpp"
#include "translate/openai_translator.hpp"
#include "translate/router.hpp"

#include <windows.h>

#include <algorithm>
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

bool load_wav_16k_mono(const std::string& path, std::vector<float>& out, std::string& err)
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

    std::vector<float> mono;
    if (audio_fmt == 1 && bps == 16) {
        const std::size_t frames = data_len / (2u * channels);
        mono.resize(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            double sum = 0.0;
            for (std::uint16_t ch = 0; ch < channels; ++ch) {
                const std::size_t off = data_off + (i * channels + ch) * 2u;
                const auto s = static_cast<std::int16_t>(rd16(off));
                sum += static_cast<double>(s) / 32768.0;
            }
            mono[i] = static_cast<float>(sum / static_cast<double>(channels));
        }
    } else if (audio_fmt == 3 && bps == 32) {
        const std::size_t frames = data_len / (4u * channels);
        mono.resize(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            double sum = 0.0;
            for (std::uint16_t ch = 0; ch < channels; ++ch) {
                float v = 0.0f;
                std::memcpy(&v, bytes.data() + data_off + (i * channels + ch) * 4u, 4);
                sum += static_cast<double>(v);
            }
            mono[i] = static_cast<float>(sum / static_cast<double>(channels));
        }
    } else {
        err = "Unsupported WAV format (fmt=" + std::to_string(audio_fmt) + ", bps=" + std::to_string(bps) + ")";
        return false;
    }

    if (sr == 16000u) {
        out = std::move(mono);
        return true;
    }

    // Simple linear resampler to 16 kHz.
    const double      ratio   = static_cast<double>(sr) / 16000.0;
    const std::size_t out_len = static_cast<std::size_t>(std::llround(static_cast<double>(mono.size()) / ratio));
    out.resize(out_len);
    for (std::size_t i = 0; i < out_len; ++i) {
        const double      src_pos = static_cast<double>(i) * ratio;
        const std::size_t idx0    = (std::min)(static_cast<std::size_t>(src_pos), mono.size() - 1);
        const std::size_t idx1    = (std::min)(idx0 + 1, mono.size() - 1);
        const double      frac    = src_pos - static_cast<double>(idx0);
        out[i]                    = static_cast<float>(mono[idx0] * (1.0 - frac) + mono[idx1] * frac);
    }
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
                  int                port)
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
                                   model_id, threads, &load_err);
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
        row.set("ok", tr.ok);
        row.set("elapsed_ms", tr.elapsed_ms);
        row.set("rtf", dur_s > 0.0 ? (tr.elapsed_ms / 1000.0) / dur_s : 0.0);
        row.set("text", tr.text);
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
                        int                port)
{
    core::ModelManager models;
    const auto*        entry = models.find(model_id);
    if (!entry) {
        std::cerr << "Unknown model ID: " << model_id << "\n";
        return 2;
    }
    if (!models.is_installed(model_id)) {
        std::cerr << "Model not installed: " << model_id << "\n";
        return 3;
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
    translate::LlamaLaunchOptions lopts{};
    lopts.port                 = port;
    lopts.use_gpu              = use_gpu;
    lopts.gpu_layers           = gpu_layers;
    lopts.gpu_device           = -1;
    lopts.cpu_threads          = threads;
    lopts.context_size         = 2048;
    lopts.low_priority         = false;
    lopts.reserve_vrchat_cores = false;
    lopts.low_lag_microbatch   = low_lag;

    std::string boot_err;
    const auto  t_load0 = std::chrono::steady_clock::now();
    const bool  booted  = llama.ensure_running(models.llama_server_exe_path(),
                                               models.path_for_id(model_id), lopts, &boot_err);
    const auto  t_load1 = std::chrono::steady_clock::now();
    const double load_ms = std::chrono::duration<double, std::milli>(t_load1 - t_load0).count();

    core::Json root = core::Json::object();
    root.set("model_id", model_id);
    root.set("model_name", entry->name);
    root.set("use_gpu", use_gpu);
    root.set("gpu_layers", use_gpu ? gpu_layers : 0);
    root.set("threads", threads);
    root.set("low_lag_microbatch", low_lag);
    root.set("load_ms", load_ms);
    root.set("loaded", booted);
    if (!booted) {
        root.set("load_error", boot_err);
        std::cout << root.dump(true) << "\n";
        return 1;
    }

    translate::EndpointSpec ep;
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
                              (model_id.find("1.8b") != std::string::npos ||
                               model_id.find("-2b-") != std::string::npos ||
                               model_id.starts_with("tiny-aya-"));

    // Warmup call (1 short sentence) so JIT/KV-cache startup doesn't skew case #1.
    {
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
            s.show_back_check = false;

            translate::TranslationRequest req;
            req.dir         = core::UtteranceDirection::outgoing_ru_to_ja;
            req.source_text = text;

            auto tr = translate::run_openai_compat_translation(ep, req, s, glossary);

            core::Json row = core::Json::object();
            row.set("id", cid);
            row.set("category", cat);
            row.set("src", src);
            row.set("dst", dst);
            row.set("tone", tone);
            row.set("source", text);
            row.set("ok", tr.ok);
            row.set("elapsed_ms", tr.elapsed_ms);
            row.set("translation", tr.translation);
            if (!tr.ok) { row.set("error", tr.error); }
            results.push(std::move(row));
        }
    }

    llama.stop();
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
    std::string input_path;
    bool        use_gpu    = true;
    int         gpu_layers = 99;
    int         threads    = 6;
    int         beam_size  = 1;
    bool        dyn_ctx    = true;
    bool        low_lag    = true;
    int         port       = 18891;

    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string_view k{argv[i]};
        const std::string      v{argv[i + 1]};
        if (k == "--mode")      { mode = v; }
        else if (k == "--model")   { model_id = v; }
        else if (k == "--input")   { input_path = v; }
        else if (k == "--gpu")     { use_gpu = (v != "0" && v != "false"); }
        else if (k == "--ngl")     { gpu_layers = std::atoi(v.c_str()); }
        else if (k == "--threads") { threads = std::atoi(v.c_str()); }
        else if (k == "--beam")    { beam_size = std::atoi(v.c_str()); }
        else if (k == "--dynctx")  { dyn_ctx = (v != "0" && v != "false"); }
        else if (k == "--lowlag")  { low_lag = (v != "0" && v != "false"); }
        else if (k == "--port")    { port = std::atoi(v.c_str()); }
    }

    if (mode == "asr") {
        return run_asr_bench(model_id, input_path, use_gpu, threads, beam_size, dyn_ctx, port);
    }
    if (mode == "translate") {
        return run_translate_bench(model_id, input_path, use_gpu, gpu_layers, threads, low_lag, port);
    }

    std::cerr << "Usage:\n"
              << "  vrc_rtt_bench --mode asr --model <id> --input <wavs.json> [--gpu 0|1] [--threads N] [--beam 1|2] [--dynctx 0|1]\n"
              << "  vrc_rtt_bench --mode translate --model <id> --input <cases.json> [--gpu 0|1] [--ngl 99] [--threads N] [--lowlag 0|1]\n";
    return 1;
}
