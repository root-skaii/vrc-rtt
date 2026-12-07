#include "asr/qwen_asr_engine.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/sysinfo.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <thread>
#include <vector>

namespace vrctt::asr {

namespace {

std::string base64_encode(const std::uint8_t* data, std::size_t len)
{
    static constexpr char k_tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        const std::uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        const std::uint32_t n  = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(k_tbl[(n >> 18) & 0x3fu]);
        out.push_back(k_tbl[(n >> 12) & 0x3fu]);
        out.push_back((i + 1 < len) ? k_tbl[(n >> 6) & 0x3fu] : '=');
        out.push_back((i + 2 < len) ? k_tbl[n & 0x3fu] : '=');
    }
    return out;
}

void append_le16(std::vector<std::uint8_t>& buf, std::uint16_t v)
{
    buf.push_back(static_cast<std::uint8_t>(v & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
}

void append_le32(std::vector<std::uint8_t>& buf, std::uint32_t v)
{
    buf.push_back(static_cast<std::uint8_t>(v & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffu));
}

} // namespace

std::string encode_pcm16k_wav_base64(std::span<const float> samples_16k)
{
    const std::uint32_t data_bytes = static_cast<std::uint32_t>(samples_16k.size() * 2);
    const std::uint32_t riff_size  = 36u + data_bytes;

    std::vector<std::uint8_t> wav;
    wav.reserve(44u + data_bytes);
    const auto push_str = [&](const char s[4]) {
        wav.insert(wav.end(), s, s + 4);
    };

    push_str("RIFF");
    append_le32(wav, riff_size);
    push_str("WAVE");
    push_str("fmt ");
    append_le32(wav, 16u);      // PCM fmt chunk size
    append_le16(wav, 1u);       // PCM format
    append_le16(wav, 1u);       // mono
    append_le32(wav, 16000u);   // 16 kHz
    append_le32(wav, 32000u);   // byte rate = 16000 * 1 * 2
    append_le16(wav, 2u);       // block align
    append_le16(wav, 16u);      // 16 bits per sample
    push_str("data");
    append_le32(wav, data_bytes);

    for (float f : samples_16k) {
        const float clamped = std::clamp(f, -1.0f, 1.0f);
        const auto  s16     = static_cast<std::int16_t>(std::lrint(clamped * 32767.0f));
        append_le16(wav, static_cast<std::uint16_t>(s16));
    }

    return base64_encode(wav.data(), wav.size());
}

std::string parse_qwen_asr_output(std::string_view raw)
{
    std::string s{raw};
    // Strip any `<think>...</think>` blocks if present.
    for (;;) {
        const auto a = s.find("<think>");
        if (a == std::string::npos) { break; }
        const auto b = s.find("</think>", a);
        if (b == std::string::npos) {
            s.erase(a);
            break;
        }
        s.erase(a, (b + 8) - a);
    }

    // Qwen3-ASR native tag: `language Russian<asr_text>Привет`
    if (const auto tag = s.find("<asr_text>"); tag != std::string::npos) {
        s.erase(0, tag + 10);
    }

    std::string trimmed = std::string{core::text::trim(s)};

    // Fallback: `language Russian\nПривет` or lone `language None`
    const std::string lo = core::text::to_lower_ascii(trimmed);
    if (lo.starts_with("language ")) {
        if (const auto nl = trimmed.find('\n'); nl != std::string::npos) {
            trimmed = std::string{core::text::trim(std::string_view{trimmed}.substr(nl + 1))};
        } else if (lo == "language none" || lo.size() <= 24) {
            // Only language header without transcript text (silence / non-speech)
            trimmed.clear();
        }
    }

    return trimmed;
}

std::string extract_qwen_lang_iso(std::string_view raw)
{
    const std::string lo  = core::text::to_lower_ascii(raw);
    const std::size_t pos = lo.find("language ");
    if (pos == std::string::npos) { return {}; }
    std::string_view rest = std::string_view{lo}.substr(pos + 9);
    std::size_t      end  = 0;
    while (end < rest.size() && rest[end] >= 'a' && rest[end] <= 'z') { ++end; }
    const std::string_view name = rest.substr(0, end);
    if (name == "russian")    { return "ru"; }
    if (name == "japanese")   { return "ja"; }
    if (name == "english")    { return "en"; }
    if (name == "korean")     { return "ko"; }
    if (name == "chinese" || name == "mandarin" || name == "cantonese") { return "zh"; }
    if (name == "german")     { return "de"; }
    if (name == "french")     { return "fr"; }
    if (name == "spanish")    { return "es"; }
    if (name == "portuguese") { return "pt"; }
    if (name == "italian")    { return "it"; }
    if (name == "polish")     { return "pl"; }
    if (name == "ukrainian")  { return "uk"; }
    if (name == "turkish")    { return "tr"; }
    if (name == "vietnamese") { return "vi"; }
    if (name == "thai")       { return "th"; }
    if (name == "indonesian") { return "id"; }
    if (name == "filipino" || name == "tagalog") { return "tl"; }
    if (name == "dutch")      { return "nl"; }
    if (name == "swedish")    { return "sv"; }
    if (name == "finnish")    { return "fi"; }
    if (name == "norwegian")  { return "no"; }
    if (name == "danish")     { return "da"; }
    if (name == "czech")      { return "cs"; }
    if (name == "hungarian")  { return "hu"; }
    if (name == "romanian")   { return "ro"; }
    if (name == "greek")      { return "el"; }
    if (name == "arabic")     { return "ar"; }
    if (name == "hindi")      { return "hi"; }
    if (name == "hebrew")     { return "he"; }
    return {};
}

std::string_view qwen_forced_lang_name(std::string_view iso_code) noexcept
{
    if (iso_code.empty() || iso_code == "auto") { return {}; }
    if (iso_code == "ru")                   { return "Russian"; }
    if (iso_code == "ja")                   { return "Japanese"; }
    if (iso_code == "en")                   { return "English"; }
    if (iso_code == "ko")                   { return "Korean"; }
    if (iso_code == "zh" || iso_code == "zh-tw") { return "Chinese"; }
    if (iso_code == "de")                   { return "German"; }
    if (iso_code == "fr")                   { return "French"; }
    if (iso_code == "es")                   { return "Spanish"; }
    if (iso_code == "pt")                   { return "Portuguese"; }
    if (iso_code == "it")                   { return "Italian"; }
    if (iso_code == "pl")                   { return "Polish"; }
    if (iso_code == "tr")                   { return "Turkish"; }
    if (iso_code == "vi")                   { return "Vietnamese"; }
    if (iso_code == "th")                   { return "Thai"; }
    if (iso_code == "id")                   { return "Indonesian"; }
    if (iso_code == "tl")                   { return "Filipino"; }
    if (iso_code == "nl")                   { return "Dutch"; }
    if (iso_code == "sv")                   { return "Swedish"; }
    if (iso_code == "fi")                   { return "Finnish"; }
    if (iso_code == "da")                   { return "Danish"; }
    if (iso_code == "cs")                   { return "Czech"; }
    if (iso_code == "hu")                   { return "Hungarian"; }
    if (iso_code == "ro")                   { return "Romanian"; }
    if (iso_code == "el")                   { return "Greek"; }
    if (iso_code == "ar")                   { return "Arabic"; }
    if (iso_code == "hi")                   { return "Hindi"; }
    return {};
}

std::string_view qwen_script_grammar(std::string_view iso_code) noexcept
{
    if (qwen_forced_lang_name(iso_code).empty()) { return {}; }
    if (iso_code == "ru") {
        // Strict Cyrillic + digits + punctuation: prevents Qwen3-ASR from outputting Latin/Portuguese/CJK
        // on short or slurred Russian words ("Чел" -> "Chell" / "céu" / "唉", "Да" -> "da").
        return R"(root ::= [а-яА-ЯёЁ0-9 .,!?…\u2014–«»\u2018\u2019\u201C\u201D\-:;'"()/%+]*)" ;
    }
    if (iso_code == "ja") {
        return R"(root ::= [\u3040-\u309F\u30A0-\u30FF\u4E00-\u9FFF\u3400-\u4DBF\u3000-\u303F\uFF01-\uFF5Ea-zA-Z0-9 .,!?…\u2014–\u2018\u2019\u201C\u201D\-:;'"()/%+]*)" ;
    }
    if (iso_code == "zh" || iso_code == "zh-tw") {
        return R"(root ::= [\u4E00-\u9FFF\u3400-\u4DBF\u3000-\u303F\uFF01-\uFF5Ea-zA-Z0-9 .,!?…\u2014–\u2018\u2019\u201C\u201D\-:;'"()/%+]*)" ;
    }
    if (iso_code == "ko") {
        return R"(root ::= [\uAC00-\uD7A3\u3130-\u318Fa-zA-Z0-9 .,!?…\u2014–\u2018\u2019\u201C\u201D\-:;'"()/%+]*)" ;
    }
    if (iso_code == "en") {
        return R"(root ::= [a-zA-Z0-9 .,!?…\u2014–\u2018\u2019\u201C\u201D\-:;'"()/%+]*)" ;
    }
    if (iso_code == "el") {
        return R"(root ::= [\u0370-\u03FF\u1F00-\u1FFF0-9 .,!?…\u2014–«»\-:;'"()/%+]*)" ;
    }
    if (iso_code == "th") {
        return R"(root ::= [\u0E00-\u0E7F0-9 .,!?…\u2014–\-:;'"()/%+]*)" ;
    }
    if (iso_code == "ar") {
        return R"(root ::= [\u0600-\u06FF0-9 .,!?…\u2014–،؛؟\-:;'"()/%+]*)" ;
    }
    if (iso_code == "hi") {
        return R"(root ::= [\u0900-\u097F0-9 .,!?…\u2014–।\-:;'"()/%+]*)" ;
    }
    // Latin-script languages (de, fr, es, pt, it, pl, tr, vi, id, tl, nl, sv, fi, da, cs, hu, ro):
    // permit Latin + accented Latin + Vietnamese while blocking Cyrillic/CJK/Thai/Arabic jumps.
    return R"(root ::= [a-zA-Z\u00C0-\u024F\u1E00-\u1EFF0-9 .,!?…\u2014–«»\u2018\u2019\u201C\u201D\-:;'"()/%+]*)" ;
}

bool parse_qwen_chat_completion(std::string_view json_body,
                                std::string&     text_out,
                                std::string&     error_out,
                                float*           avg_logprob_out,
                                std::string*     detected_lang_out)
{
    text_out.clear();
    error_out.clear();
    if (avg_logprob_out != nullptr) { *avg_logprob_out = 0.0f; }
    if (detected_lang_out != nullptr) { detected_lang_out->clear(); }

    const auto j = core::Json::parse(json_body);
    if (!j) {
        error_out = "Invalid JSON from Qwen3-ASR server";
        return false;
    }
    const auto* choices = j->find("choices");
    if (!choices || !choices->is_array() || choices->as_array()->empty()) {
        error_out = "Missing choices in Qwen3-ASR response";
        return false;
    }
    const auto& choice0 = (*choices->as_array())[0];
    const auto* msg     = choice0.find("message");
    if (!msg) {
        error_out = "Missing message in Qwen3-ASR response";
        return false;
    }
    if (const auto* c = msg->find("content"); c != nullptr && c->is_string()) {
        if (detected_lang_out != nullptr && detected_lang_out->empty()) {
            *detected_lang_out = extract_qwen_lang_iso(c->as_string());
        }
        text_out = parse_qwen_asr_output(c->as_string());
    }
    // Older/default reasoning-parser builds may place `<asr_text>` or `language X` inside `reasoning_content`.
    if (text_out.empty()) {
        if (const auto* rc = msg->find("reasoning_content"); rc != nullptr && rc->is_string()) {
            if (detected_lang_out != nullptr && detected_lang_out->empty()) {
                *detected_lang_out = extract_qwen_lang_iso(rc->as_string());
            }
            text_out = parse_qwen_asr_output(rc->as_string());
        }
    }

    if (avg_logprob_out != nullptr) {
        if (const auto* lp_obj = choice0.find("logprobs"); lp_obj != nullptr) {
            if (const auto* lp_arr = lp_obj->find("content"); lp_arr != nullptr && lp_arr->is_array()) {
                bool   after_tag   = false;
                double lp_after    = 0.0;
                int    n_after     = 0;
                double lp_fallback = 0.0;
                int    n_fallback  = 0;

                for (const auto& item : *lp_arr->as_array()) {
                    const auto* tok_v = item.find("token");
                    const auto* lp_v  = item.find("logprob");
                    if (!tok_v || !tok_v->is_string() || !lp_v || !lp_v->is_number()) { continue; }
                    const std::string_view tok = tok_v->as_string();
                    if (tok.empty()) { continue; } // skip EOS token
                    const double lp = lp_v->as_number();

                    if (tok.find("<asr_text>") != std::string_view::npos) {
                        after_tag = true;
                        continue;
                    }
                    if (after_tag) {
                        lp_after += lp;
                        ++n_after;
                    } else if (tok != "language") {
                        lp_fallback += lp;
                        ++n_fallback;
                    }
                }
                if (n_after > 0) {
                    *avg_logprob_out = static_cast<float>(lp_after / static_cast<double>(n_after));
                } else if (n_fallback > 0) {
                    *avg_logprob_out = static_cast<float>(lp_fallback / static_cast<double>(n_fallback));
                }
            }
        }
    }
    return true;
}

QwenAsrEngine::~QwenAsrEngine()
{
    unload_model();
}

bool QwenAsrEngine::health_ping(int port)
{
    const auto r = core::http_get(std::format("http://127.0.0.1:{}/health", port), "VRC-RTT/0.1", 600);
    return r.status_code == 200;
}

void QwenAsrEngine::stop_server_locked()
{
    model_loaded_.store(false, std::memory_order_release);
    active_gpu_.store(false, std::memory_order_release);
    consecutive_failures_ = 0;
    if (proc_ != nullptr) {
        ::TerminateProcess(static_cast<HANDLE>(proc_), 0);
        ::WaitForSingleObject(static_cast<HANDLE>(proc_), 2000);
        ::CloseHandle(static_cast<HANDLE>(proc_));
        proc_ = nullptr;
    }
    job_.close();
}

bool QwenAsrEngine::start_server_locked(std::string_view llama_exe_path,
                                        std::string_view gguf_path,
                                        std::string_view mmproj_path,
                                        bool             use_gpu,
                                        int              port,
                                        int              cpu_threads,
                                        int              gpu_device,
                                        bool             low_priority,
                                        bool             reserve_vrchat_cores,
                                        bool             safe_fallback,
                                        std::string*     err_out)
{
    stop_server_locked();
    (void)job_.create();

    const int          ngl     = use_gpu ? 99 : 0;
    const int          threads = std::clamp(cpu_threads, 1, 16);
    const std::wstring wexe    = core::text::widen(llama_exe_path);
    const std::wstring wdir    = std::filesystem::path{wexe}.parent_path().wstring();
    std::wstring       wcmd    = std::format(
        L"\"{}\" -m \"{}\" -mm \"{}\" --host 127.0.0.1 --port {} -ngl {} -t {} -c 1024 -np 1 --reasoning-format none --no-webui{}",
        wexe, core::text::widen(gguf_path), core::text::widen(mmproj_path),
        port, ngl, threads,
        use_gpu ? L"" : L" --no-mmproj-offload");
    if (!safe_fallback) {
        wcmd += L" -fa on --cache-ram 0 --reasoning-budget 0";
        if (low_priority) { wcmd += L" --poll 0"; }
        if (use_gpu && gpu_device >= 0) { wcmd += std::format(L" --main-gpu {}", gpu_device); }
    }

    STARTUPINFOW si{};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    DWORD create_flags = CREATE_NO_WINDOW;
    if (low_priority) { create_flags |= BELOW_NORMAL_PRIORITY_CLASS; }

    if (!::CreateProcessW(wexe.c_str(), wcmd.data(), nullptr, nullptr, FALSE,
                          create_flags, nullptr, wdir.c_str(), &si, &pi)) {
        if (err_out) { *err_out = "Failed to launch llama-server for Qwen3-ASR (" + std::to_string(::GetLastError()) + ")"; }
        core::log::error("ASR", "Failed to start Qwen3-ASR llama-server (err={})", ::GetLastError());
        return false;
    }

    (void)job_.assign_process(pi.hProcess);
    if (reserve_vrchat_cores) {
        const std::uint64_t mask = core::compute_vrc_safe_affinity_mask(std::thread::hardware_concurrency());
        if (mask != 0) {
            (void)::SetProcessAffinityMask(pi.hProcess, static_cast<DWORD_PTR>(mask));
        }
    }
    ::CloseHandle(pi.hThread);
    proc_           = pi.hProcess;
    port_           = port;
    llama_exe_path_ = std::string{llama_exe_path};
    model_path_     = std::string{gguf_path};
    mmproj_path_    = std::string{mmproj_path};

    core::log::info("ASR", "Starting Qwen3-ASR server on 127.0.0.1:{} ({})...",
                    port, use_gpu ? "GPU" : "CPU");

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
    while (std::chrono::steady_clock::now() < deadline) {
        DWORD code = 0;
        if (!::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) || code != STILL_ACTIVE) {
            ::CloseHandle(static_cast<HANDLE>(proc_));
            proc_ = nullptr;
            if (err_out) { *err_out = "Qwen3-ASR server exited during load (code " + std::to_string(code) + ")"; }
            core::log::error("ASR", "Qwen3-ASR llama-server exited during load (code {})", code);
            return false;
        }
        if (health_ping(port)) {
            consecutive_failures_ = 0;
            active_gpu_.store(use_gpu, std::memory_order_release);
            model_loaded_.store(true, std::memory_order_release);
            core::log::info("ASR", "Qwen3-ASR ready ({}, backend={})", gguf_path, use_gpu ? "GPU" : "CPU");
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }

    stop_server_locked();
    if (err_out) { *err_out = "Timed out waiting for Qwen3-ASR server startup"; }
    core::log::error("ASR", "Timed out waiting for Qwen3-ASR server health check");
    return false;
}

bool QwenAsrEngine::load_model(std::string_view llama_exe_path,
                               std::string_view gguf_path,
                               std::string_view mmproj_path,
                               bool             use_gpu,
                               int              port,
                               std::string*     err_out,
                               int              cpu_threads,
                               int              gpu_device,
                               bool             low_priority,
                               bool             reserve_vrchat_cores)
{
    struct LoadingGuard {
        std::atomic<bool>& flag;
        explicit LoadingGuard(std::atomic<bool>& f) noexcept : flag{f} { flag.store(true, std::memory_order_release); }
        ~LoadingGuard() { flag.store(false, std::memory_order_release); }
    } loading_guard{loading_};

    std::error_code ec;
    if (!std::filesystem::is_regular_file(core::text::widen(llama_exe_path), ec)) {
        if (err_out) { *err_out = "Install a Local Translation Engine (llama-server) in Models section 3 to run Qwen3-ASR"; }
        core::log::warn("ASR", "Qwen3-ASR requires llama-server.exe (install engine in Models section 3)");
        unload_model();
        return false;
    }
    if (!std::filesystem::is_regular_file(core::text::widen(gguf_path), ec) ||
        !std::filesystem::is_regular_file(core::text::widen(mmproj_path), ec)) {
        if (err_out) { *err_out = "Qwen3-ASR GGUF or audio projector (mmproj) is not downloaded"; }
        unload_model();
        return false;
    }

    const std::lock_guard lock{mu_};
    if (proc_ != nullptr) {
        DWORD code = 0;
        if (::GetExitCodeProcess(static_cast<HANDLE>(proc_), &code) && code == STILL_ACTIVE &&
            llama_exe_path_ == llama_exe_path && model_path_ == gguf_path && mmproj_path_ == mmproj_path &&
            active_gpu_.load(std::memory_order_acquire) == use_gpu && port_ == port &&
            health_ping(port_)) {
            model_loaded_.store(true, std::memory_order_release);
            return true;
        }
    }

    std::string first_err;
    if (start_server_locked(llama_exe_path, gguf_path, mmproj_path, use_gpu, port,
                            cpu_threads, gpu_device, low_priority, reserve_vrchat_cores, false, &first_err)) {
        return true;
    }
    if (start_server_locked(llama_exe_path, gguf_path, mmproj_path, use_gpu, port,
                            cpu_threads, gpu_device, low_priority, reserve_vrchat_cores, true, &first_err)) {
        return true;
    }
    if (use_gpu) {
        core::log::warn("ASR", "Qwen3-ASR GPU start failed ({}); retrying on CPU", first_err);
        if (start_server_locked(llama_exe_path, gguf_path, mmproj_path, false, port,
                                cpu_threads, -1, low_priority, reserve_vrchat_cores, true, err_out)) {
            return true;
        }
        return false;
    }
    if (err_out) { *err_out = std::move(first_err); }
    return false;
}

void QwenAsrEngine::unload_model()
{
    const std::lock_guard lock{mu_};
    stop_server_locked();
    llama_exe_path_.clear();
    model_path_.clear();
    mmproj_path_.clear();
}

std::string QwenAsrEngine::loaded_model_path() const
{
    const std::lock_guard lock{mu_};
    return model_path_;
}

std::string QwenAsrEngine::runtime_backend_label() const
{
    if (loading_.load(std::memory_order_acquire)) { return "Loading Qwen3-ASR..."; }
    if (!model_loaded_.load(std::memory_order_acquire)) { return "Unloaded"; }
    return active_gpu_.load(std::memory_order_acquire) ? "Qwen3-ASR GPU" : "Qwen3-ASR CPU";
}

TranscribeResult QwenAsrEngine::transcribe(const TranscribeRequest& req)
{
    TranscribeResult out;
    if (req.samples_16k.empty()) {
        out.error = "Empty audio buffer";
        return out;
    }

    const std::lock_guard lock{mu_};
    if (!model_loaded_.load(std::memory_order_acquire) || llama_exe_path_.empty() || model_path_.empty()) {
        out.error = "Qwen3-ASR server not loaded";
        return out;
    }

    // Verify child llama-server is alive; auto-recover (with GPU -> CPU fallback) if it exited mid-session.
    DWORD exit_code = 0;
    const bool alive = (proc_ != nullptr && ::GetExitCodeProcess(static_cast<HANDLE>(proc_), &exit_code) &&
                        exit_code == STILL_ACTIVE);
    if (!alive) {
        const std::string exe = llama_exe_path_;
        const std::string mod = model_path_;
        const std::string mm  = mmproj_path_;
        const int         prt = port_;
        std::string       rerr;
        if (!start_server_locked(exe, mod, mm, false, prt, 4, -1, true, true, true, &rerr)) {
            out.error = "Qwen3-ASR recovery failed: " + rerr;
            return out;
        }
    }

    const std::string wav_b64 = encode_pcm16k_wav_base64(req.samples_16k);

    core::Json audio_obj = core::Json::object();
    audio_obj.set("data", wav_b64);
    audio_obj.set("format", "wav");

    core::Json part = core::Json::object();
    part.set("type", "input_audio");
    part.set("input_audio", std::move(audio_obj));

    core::Json content = core::Json::array();
    content.push(std::move(part));

    core::Json user_msg = core::Json::object();
    user_msg.set("role", "user");
    user_msg.set("content", std::move(content));

    core::Json msgs = core::Json::array();
    msgs.push(std::move(user_msg));

    // Lock Qwen3-ASR to the requested language via native assistant prefill (`language <Name><asr_text>`).
    // Prevents fast, clipped, or slurred speech from mis-triggering random languages (Polish/Thai/Indonesian/etc.)
    // while keeping auto-detect untouched when `req.language` is empty or "auto".
    const std::string_view forced_lang = qwen_forced_lang_name(req.language);
    if (!forced_lang.empty()) {
        core::Json asst_prefill = core::Json::object();
        asst_prefill.set("role", "assistant");
        asst_prefill.set("content", std::format("language {}<asr_text>", forced_lang));
        msgs.push(std::move(asst_prefill));
    }

    core::Json payload = core::Json::object();
    payload.set("model", "qwen3-asr");
    payload.set("messages", std::move(msgs));
    payload.set("temperature", 0.0);
    payload.set("max_tokens", 160);
    payload.set("stream", false);
    payload.set("logprobs", true);
    payload.set("top_logprobs", 1);
    const std::string_view grammar = qwen_script_grammar(req.language);
    if (!forced_lang.empty() && !grammar.empty()) {
        payload.set("grammar", std::string{grammar});
    }

    const std::string url = std::format("http://127.0.0.1:{}/v1/chat/completions", port_);
    const auto        t0  = std::chrono::steady_clock::now();
    const auto        r   = core::http_post_json(url, payload.dump(false), {}, 12000);
    const auto        t1  = std::chrono::steady_clock::now();
    out.elapsed_ms        = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!r.ok()) {
        out.error = r.error.empty() ? ("HTTP " + std::to_string(r.status_code)) : r.error;
        if (!r.body.empty()) { out.error += ": " + r.body.substr(0, 140); }
        ++consecutive_failures_;
        if (consecutive_failures_ >= 2 || !health_ping(port_)) {
            core::log::warn("ASR", "Qwen3-ASR inference error ({}); restarting server on CPU...", out.error);
            std::string       rerr;
            const std::string exe = llama_exe_path_;
            const std::string mod = model_path_;
            const std::string mm  = mmproj_path_;
            const int         prt = port_;
            (void)start_server_locked(exe, mod, mm, false, prt, 4, -1, true, true, true, &rerr);
        }
        return out;
    }

    if (!parse_qwen_chat_completion(r.body, out.text, out.error, &out.avg_logprob, &out.detected_language)) {
        return out;
    }
    if (!forced_lang.empty() && out.detected_language.empty()) {
        out.detected_language = (req.language == "zh-tw") ? std::string{"zh"} : req.language;
    }
    consecutive_failures_  = 0;
    out.avg_no_speech_prob = out.text.empty() ? 1.0f : 0.0f;
    out.ok                 = true;
    return out;
}

} // namespace vrctt::asr
