#include "core/models.hpp"

#include "core/archive.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/paths.hpp"
#include "core/sysinfo.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <filesystem>
#include <format>
#include <thread>

namespace vrctt::core {

namespace {

bool is_nvidia_blackwell_gpu(std::string_view gpu_name) noexcept
{
    const std::string lo = text::to_lower_ascii(gpu_name);
    if (lo.find("nvidia") == std::string::npos && lo.find("rtx") == std::string::npos) { return false; }
    return lo.find("rtx 50") != std::string::npos ||
           lo.find("5090") != std::string::npos ||
           lo.find("5080") != std::string::npos ||
           lo.find("5070") != std::string::npos ||
           lo.find("5060") != std::string::npos ||
           lo.find("5050") != std::string::npos;
}

bool is_nvidia_gpu_name(std::string_view gpu_name) noexcept
{
    const std::string lo = text::to_lower_ascii(gpu_name);
    return lo.find("nvidia") != std::string::npos ||
           lo.find("geforce") != std::string::npos ||
           lo.find("rtx") != std::string::npos ||
           lo.find("gtx") != std::string::npos;
}

bool run_cancelable_setup_command(const std::filesystem::path& exe_path,
                                  std::wstring_view            args,
                                  const std::filesystem::path& work_dir,
                                  CancelableDownload&          ctrl,
                                  std::string&                 err_out)
{
    if (ctrl.cancel.load(std::memory_order_acquire)) {
        err_out = "Setup cancelled";
        return false;
    }
    std::wstring cmd = std::format(L"\"{}\"", exe_path.wstring());
    if (!args.empty()) {
        cmd.push_back(L' ');
        cmd.append(args);
    }

    STARTUPINFOW si{};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                          nullptr, work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi)) {
        err_out = "Failed to run setup tool (" + std::to_string(::GetLastError()) + ")";
        return false;
    }

    for (;;) {
        const DWORD w = ::WaitForSingleObject(pi.hProcess, 250);
        if (w == WAIT_OBJECT_0) { break; }
        if (ctrl.cancel.load(std::memory_order_acquire)) {
            ::TerminateProcess(pi.hProcess, 1);
            ::WaitForSingleObject(pi.hProcess, 2000);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            err_out = "Setup cancelled";
            return false;
        }
    }

    DWORD exit_code = 1;
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (exit_code != 0) {
        err_out = "Setup command exited with code " + std::to_string(exit_code);
        return false;
    }
    return true;
}

std::string resolve_github_asset_url(std::string_view repo_releases_api,
                                     std::string_view prefix_opt,
                                     std::string_view contains_opt,
                                     std::string_view suffix_opt)
{
    const HttpResponse r = http_get(repo_releases_api, "VRC-RTT-ModelManager/0.1", 12000);
    if (!r.ok()) { return {}; }
    const auto j = Json::parse(r.body);
    if (!j) { return {}; }

    auto scan_release = [&](const Json& rel) -> std::string {
        const auto* assets = rel.find("assets");
        if (!assets || !assets->is_array()) { return {}; }
        for (const auto& a : *assets->as_array()) {
            const auto* name = a.find("name");
            const auto* url  = a.find("browser_download_url");
            if (!name || !url) { continue; }
            const std::string_view sv = name->as_string();
            if (!prefix_opt.empty() && !sv.starts_with(prefix_opt)) { continue; }
            if (!contains_opt.empty() && sv.find(contains_opt) == std::string_view::npos) { continue; }
            if (!suffix_opt.empty() && !sv.ends_with(suffix_opt)) { continue; }
            return std::string{url->as_string()};
        }
        return {};
    };

    if (j->is_array()) {
        for (const auto& rel : *j->as_array()) {
            if (auto u = scan_release(rel); !u.empty()) { return u; }
        }
    } else if (j->is_object()) {
        return scan_release(*j);
    }
    return {};
}

std::string resolve_llama_asset_url(std::string_view prefix_opt, std::string_view suffix)
{
    return resolve_github_asset_url(
        "https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=8",
        prefix_opt, {}, suffix);
}

std::string resolve_special_url(std::string_view token)
{
    if (token == "github://ggml-org/llama.cpp/vulkan") {
        return resolve_llama_asset_url("llama-", "win-vulkan-x64.zip");
    }
    if (token == "github://ggml-org/llama.cpp/cpu") {
        return resolve_llama_asset_url("llama-", "win-cpu-x64.zip");
    }
    if (token == "github://ggml-org/llama.cpp/cuda") {
        if (auto u = resolve_llama_asset_url("llama-", "win-cuda-12.4-x64.zip"); !u.empty()) { return u; }
        return resolve_github_asset_url("https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=8",
                                        "llama-", "win-cuda-12.", "-x64.zip");
    }
    if (token == "github://ggml-org/llama.cpp/cudart") {
        if (auto u = resolve_llama_asset_url("cudart-llama-", "win-cuda-12.4-x64.zip"); !u.empty()) { return u; }
        return resolve_github_asset_url("https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=8",
                                        "cudart-llama-", "win-cuda-12.", "-x64.zip");
    }
    if (token == "github://ggml-org/llama.cpp/cuda13") {
        return resolve_github_asset_url("https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=8",
                                        "llama-", "win-cuda-13.", "-x64.zip");
    }
    if (token == "github://ggml-org/llama.cpp/cudart13") {
        return resolve_github_asset_url("https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=8",
                                        "cudart-llama-", "win-cuda-13.", "-x64.zip");
    }
    if (token == "github://k2-fsa/sherpa-onnx/win-x64-shared") {
        // Full TTS-enabled bundle (~8.15 MB): C API + ONNX Runtime DLLs for TTS (Supertonic/Kokoro/VITS/Matcha) + ASR/VAD/GTCRN.
        // Match exact suffix so we never accidentally pick `-no-tts` builds.
        constexpr std::string_view k_repo = "https://api.github.com/repos/k2-fsa/sherpa-onnx/releases/latest";
        for (const std::string_view suffix : {
                 "win-x64-shared-MT-Release-lib.tar.bz2",
                 "win-x64-shared-MT-Release.tar.bz2",
                 "win-x64-shared-MD-Release-lib.tar.bz2",
                 "win-x64-shared-MD-Release.tar.bz2",
             }) {
            if (auto u = resolve_github_asset_url(k_repo, "sherpa-onnx-", {}, suffix); !u.empty()) {
                return u;
            }
        }
        return {};
    }
    return std::string{token};
}

bool is_archive_file(std::string_view fn) noexcept
{
    return fn.ends_with(".tar.bz2") || fn.ends_with(".tar.gz") || fn.ends_with(".zip") ||
           fn.ends_with(".7z") || fn.ends_with(".7z.001");
}

} // namespace

ModelManager::ModelManager()
{
    catalog_ = {
        {
            "silero-vad-v6",
            "Silero VAD v6.2.0",
            "RECOMMENDED (~864 KB)",
            "Fastest & cleanest neural Voice Activity Detection (~0.003x RTF CPU, 0% noise false positives, zero extra runtime).",
            ModelKind::silero_vad,
            "ggml-silero-v6.2.0.bin",
            "https://huggingface.co/ggml-org/whisper-vad/resolve/main/ggml-silero-v6.2.0.bin",
            {}, {},
            885098,
            true, true, true,
            {},
        },
        {
            "ten-vad",
            "TEN VAD (16 ms Alternative)",
            "ALT VAD (~324 KB)",
            "Alternative 16 ms ONNX VAD (more sensitive on very quiet whispers, slightly higher CPU & noise false positives than Silero; requires Sherpa-ONNX).",
            ModelKind::silero_vad,
            "ten-vad.onnx",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/ten-vad.onnx",
            {}, {},
            332211ULL,
            false, false, false,
            {},
        },
        {
            "gtcrn-denoiser",
            "GTCRN Neural Speech Denoiser",
            "HEAVY DENOISE (~523 KB)",
            "Optional neural mic denoiser (~0.07x RTF CPU; adds ~200-500 ms per utterance) for very loud mechanical keyboards/fans (requires Sherpa-ONNX).",
            ModelKind::audio_enhancer,
            "gtcrn_simple.onnx",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/speech-enhancement-models/gtcrn_simple.onnx",
            {}, {},
            535638ULL,
            false, false, false,
            {},
        },
        {
            "whisper-medium-en-q5_0",
            "Whisper Medium English (Q5_0)",
            "BEST EN (~514 MB)",
            "English-only 24-layer Whisper Medium; crisp English recognition with minimal hallucinations.",
            ModelKind::whisper_asr,
            "ggml-medium.en-q5_0.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-medium.en-q5_0.bin",
            {}, {},
            539225533ULL,
            false, false, false,
            "en",
        },
        {
            "whisper-small-en-q5_1",
            "Whisper Small English (Q5_1)",
            "FAST EN (~181 MB)",
            "Lightweight English-only Whisper Small; ultra-fast on CPU or low-VRAM GPUs.",
            ModelKind::whisper_asr,
            "ggml-small.en-q5_1.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-small.en-q5_1.bin",
            {}, {},
            190098681ULL,
            false, false, false,
            "en",
        },
        {
            "whisper-turbo-de-q5_0",
            "Whisper Turbo German (Q5_0)",
            "BEST DE (~547 MB)",
            "German fine-tune of Whisper Large-v3-Turbo; fast and accurate German speech recognition.",
            ModelKind::whisper_asr,
            "ggml-whisper-large-v3-turbo-german-q5_0.bin",
            "https://huggingface.co/JoaoZaokk/whisper-large-v3-turbo-german-ggml/resolve/main/ggml-whisper-large-v3-turbo-german-q5_0.bin",
            {}, {},
            574041195ULL,
            false, false, false,
            "de",
        },
        {
            "whisper-turbo-ru-q8_0",
            "Whisper Turbo Russian (Q8_0)",
            "FAST RU (~834 MB)",
            "Russian fine-tune of Whisper Large-v3-Turbo; fast ~200 ms Russian recognition (~1.0 GB VRAM).",
            ModelKind::whisper_asr,
            "ggml-large-v3-turbo-russian-q8_0.bin",
            "https://huggingface.co/baykart/whisper-large-v3-turbo-russian-q8_0-ggml/resolve/main/model.bin",
            {}, {},
            874188075ULL,
            false, false, false,
            "ru",
        },
        {
            "whisper-large-v3-ru-q5_0",
            "Whisper Large-v3 Russian Podlodka (Q5_0)",
            "BEST RU (~1.01 GB)",
            "Russian conversational/podcast fine-tune (32 layers); top Russian accuracy (~1.3 GB VRAM).",
            ModelKind::whisper_asr,
            "ggml-large-v3-russian-ties-podlodka-v1.2-q5_0.bin",
            "https://huggingface.co/Pomni/whisper-large-v3-russian-ties-podlodka-v1.2-ggml-allquants/resolve/main/ggml-large-v3-russian-ties-podlodka-v1.2-q5_0.bin",
            {}, {},
            1081140203ULL,
            false, false, false,
            "ru",
        },
        {
            "parakeet-tdt-0.6b-v3-q8",
            "Parakeet TDT 0.6B v3 (Q8_0)",
            "BEST EU+RU (~638 MB)",
            "NVIDIA FastConformer TDT (25 EU langs + RU/UK); ~112 ms Vulkan GPU, zero silence hallucinations.",
            ModelKind::whisper_asr,
            "ggml-parakeet-tdt-0.6b-v3-q8_0.bin",
            "https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-q8_0.bin",
            {}, {},
            668757119ULL,
            false, true, true,
            "ru,en,de,fr,es,pt,it,pl,uk,nl,sv,fi,da,cs,hu,ro,el",
        },
        {
            "parakeet-tdt-0.6b-v3-q4",
            "Parakeet TDT 0.6B v3 (Q4_K)",
            "FAST CPU EU+RU (~396 MB)",
            "4-bit NVIDIA Parakeet TDT (25 EU langs + RU/UK); ~440 ms on pure CPU (0 VRAM!), zero hallucinations.",
            ModelKind::whisper_asr,
            "ggml-parakeet-tdt-0.6b-v3-q4_k.bin",
            "https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-q4_k.bin",
            {}, {},
            415611879ULL,
            true, false, false,
            "ru,en,de,fr,es,pt,it,pl,uk,nl,sv,fi,da,cs,hu,ro,el",
        },
        {
            "sherpa-gigaam-v4-ru-en",
            "GigaAM-v4 RU+EN Punctuated (ONNX INT8)",
            "BEST CPU RU+EN (~159 MB)",
            "Sber Zapformer RNN-T (5.99% RU WER + native EN code-switching & punctuation, 0 VRAM CPU via Sherpa-ONNX).",
            ModelKind::whisper_asr,
            "sherpa-onnx-nemo-transducer-punct-giga-am-v4-ru-en-2026-11-28.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-nemo-transducer-punct-giga-am-v4-ru-en-2026-11-28.tar.bz2",
            {}, {},
            166999918ULL,
            false, false, false,
            "ru,en",
        },
        {
            "sherpa-parakeet-ja-int8",
            "Parakeet TDT-CTC 0.6B JA (ONNX INT8)",
            "FAST CPU JA (~467 MB)",
            "NVIDIA FastConformer Japanese specialist (0 VRAM CPU via Sherpa-ONNX runtime); zero silence hallucinations.",
            ModelKind::whisper_asr,
            "sherpa-onnx-nemo-parakeet-tdt_ctc-0.6b-ja-35000-int8.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-nemo-parakeet-tdt_ctc-0.6b-ja-35000-int8.tar.bz2",
            {}, {},
            489389564ULL,
            false, false, false,
            "ja",
        },
        {
            "sherpa-sensevoice-int8",
            "SenseVoiceSmall CJK+EN (ONNX INT8)",
            "BEST CPU CJK (~158 MB)",
            "Alibaba 2025-09 non-autoregressive ASR (JA/ZH/KO/EN, ~230 ms 0-VRAM CPU via Sherpa-ONNX); matches Whisper Turbo JA accuracy.",
            ModelKind::whisper_asr,
            "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2025-09-09.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2025-09-09.tar.bz2",
            {}, {},
            165812000ULL,
            false, false, false,
            "ja,zh,zh-tw,ko,en",
        },
        {
            "sherpa-moonshine-ja",
            "Moonshine v2 Base JA (ONNX INT8)",
            "LIGHT CPU JA (~99 MB)",
            "Useful Sensors variable-length Japanese CPU ASR (~99 MB via Sherpa-ONNX); fast short-utterance recognition with 0 VRAM.",
            ModelKind::whisper_asr,
            "sherpa-onnx-moonshine-base-ja-quantized-2026-02-27.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-moonshine-base-ja-quantized-2026-02-27.tar.bz2",
            {}, {},
            104162109ULL,
            false, false, false,
            "ja",
        },
        {
            "sherpa-moonshine-ko",
            "Moonshine v2 Tiny KO (ONNX INT8)",
            "ULTRA-LIGHT CPU KO (~47 MB)",
            "Useful Sensors variable-length Korean CPU ASR (~47 MB via Sherpa-ONNX); fast short-utterance recognition with 0 VRAM.",
            ModelKind::whisper_asr,
            "sherpa-onnx-moonshine-tiny-ko-quantized-2026-02-27.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-moonshine-tiny-ko-quantized-2026-02-27.tar.bz2",
            {}, {},
            49200000ULL,
            false, false, false,
            "ko",
        },
        {
            "sherpa-moonshine-zh",
            "Moonshine v2 Base ZH (ONNX INT8)",
            "LIGHT CPU ZH (~95 MB)",
            "Useful Sensors variable-length Chinese CPU ASR (~95 MB via Sherpa-ONNX); fast short-utterance recognition with 0 VRAM.",
            ModelKind::whisper_asr,
            "sherpa-onnx-moonshine-base-zh-quantized-2026-02-27.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-moonshine-base-zh-quantized-2026-02-27.tar.bz2",
            {}, {},
            99900000ULL,
            false, false, false,
            "zh,zh-tw",
        },
        {
            "sherpa-moonshine-en",
            "Moonshine v2 Base EN (ONNX INT8)",
            "LIGHT CPU EN (~106 MB)",
            "Useful Sensors variable-length English CPU ASR (~106 MB via Sherpa-ONNX); crisp short-utterance recognition with 0 VRAM.",
            ModelKind::whisper_asr,
            "sherpa-onnx-moonshine-base-en-quantized-2026-02-27.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-moonshine-base-en-quantized-2026-02-27.tar.bz2",
            {}, {},
            111266225ULL,
            false, false, false,
            "en",
        },
        {
            "qwen3-asr-0.6b-q8",
            "Qwen3-ASR 0.6B (Q8_0)",
            "FAST MODERN (~972 MB)",
            "Alibaba Qwen3-ASR 0.6B + audio projector; fast multilingual recognition (30+ languages) via llama-server (GPU or CPU).",
            ModelKind::whisper_asr,
            "Qwen3-ASR-0.6B-Q8_0.gguf",
            "https://huggingface.co/ggml-org/Qwen3-ASR-0.6B-GGUF/resolve/main/Qwen3-ASR-0.6B-Q8_0.gguf",
            "mmproj-Qwen3-ASR-0.6B-Q8_0.gguf",
            "https://huggingface.co/ggml-org/Qwen3-ASR-0.6B-GGUF/resolve/main/mmproj-Qwen3-ASR-0.6B-Q8_0.gguf",
            1019142080ULL,
            false, false, false,
        },
        {
            "qwen3-asr-1.7b-q8",
            "Qwen3-ASR 1.7B (Q8_0)",
            "BEST MODERN (~2.35 GB)",
            "Alibaba Qwen3-ASR 1.7B + audio projector; top local multilingual accuracy (30+ languages) via llama-server (GPU or CPU).",
            ModelKind::whisper_asr,
            "Qwen3-ASR-1.7B-Q8_0.gguf",
            "https://huggingface.co/ggml-org/Qwen3-ASR-1.7B-GGUF/resolve/main/Qwen3-ASR-1.7B-Q8_0.gguf",
            "mmproj-Qwen3-ASR-1.7B-Q8_0.gguf",
            "https://huggingface.co/ggml-org/Qwen3-ASR-1.7B-GGUF/resolve/main/mmproj-Qwen3-ASR-1.7B-Q8_0.gguf",
            2520744608ULL,
            false, false, false,
        },
        {
            "whisper-large-v3-f16",
            "Whisper Large-v3 (Full FP16)",
            "MAX ACCURACY (~2.88 GB)",
            "Full 32-layer Whisper Large-v3 without quantization; highest multilingual accuracy (~3.5 GB VRAM).",
            ModelKind::whisper_asr,
            "ggml-large-v3.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3.bin",
            {}, {},
            3095033483ULL,
            false, false, false,
        },
        {
            "whisper-large-v3-q5_0",
            "Whisper Large-v3 (Q5_0)",
            "HIGH ACCURACY (~1.01 GB)",
            "Full 32-layer Whisper Large-v3 (5-bit); far stronger multilingual accuracy than Turbo (~1.3 GB VRAM).",
            ModelKind::whisper_asr,
            "ggml-large-v3-q5_0.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3-q5_0.bin",
            {}, {},
            1081140203ULL,
            false, false, false,
        },
        {
            "whisper-large-v3-turbo-f16",
            "Whisper Large-v3-Turbo (FP16)",
            "SHARP TURBO (~1.51 GB)",
            "Unquantized 4-layer multilingual Turbo decoder; faster than Large-v3 with zero quant loss.",
            ModelKind::whisper_asr,
            "ggml-large-v3-turbo.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3-turbo.bin",
            {}, {},
            1624555275ULL,
            false, false, false,
        },
        {
            "whisper-large-v3-turbo-q8_0",
            "Whisper Large-v3-Turbo (Q8_0)",
            "FAST GPU (~834 MB)",
            "Fast 4-layer multilingual Turbo decoder; great speed and accuracy across languages (~1.1 GB VRAM).",
            ModelKind::whisper_asr,
            "ggml-large-v3-turbo-q8_0.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3-turbo-q8_0.bin",
            {}, {},
            874188075,
            false, false, true,
        },
        {
            "whisper-large-v3-turbo-q5_0",
            "Whisper Large-v3-Turbo (Q5_0)",
            "BALANCED (~547 MB)",
            "5-bit quantized Turbo model; ideal for 3-6 GB GPUs with almost no WER loss.",
            ModelKind::whisper_asr,
            "ggml-large-v3-turbo-q5_0.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3-turbo-q5_0.bin",
            {}, {},
            574041195,
            false, true, false,
        },
        {
            "whisper-medium-q8_0",
            "Whisper Medium (Q8_0)",
            "MID-TIER (~785 MB)",
            "Classic 24-layer multilingual Medium (8-bit); strong accuracy when Turbo skips subtle endings.",
            ModelKind::whisper_asr,
            "ggml-medium-q8_0.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-medium-q8_0.bin",
            {}, {},
            823369779ULL,
            false, false, false,
        },
        {
            "whisper-medium-q5_0",
            "Whisper Medium (Q5_0)",
            "MID-LIGHT (~514 MB)",
            "5-bit 24-layer multilingual Medium; balanced accuracy for 2-4 GB GPUs.",
            ModelKind::whisper_asr,
            "ggml-medium-q5_0.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-medium-q5_0.bin",
            {}, {},
            539212467ULL,
            false, false, false,
        },
        {
            "whisper-small-q5_1",
            "Whisper Small (Q5_1)",
            "POTATO / CPU (~181 MB)",
            "Lightweight multilingual ASR for CPU-only laptops or weak iGPUs.",
            ModelKind::whisper_asr,
            "ggml-small-q5_1.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-small-q5_1.bin",
            {}, {},
            190085487,
            true, false, false,
        },
        {
            "llama-runtime-vulkan",
            "Local LLM Runtime (llama-server Vulkan)",
            "LOCAL ENGINE (~38 MB)",
            "Official llama.cpp Vulkan/CPU server binary (NVIDIA, AMD, Intel).",
            ModelKind::llama_runtime,
            "llama-runtime-win-x64.zip",
            "github://ggml-org/llama.cpp/vulkan",
            {}, {},
            38000000,
            false, true, true,
        },
        {
            "llama-runtime-cuda",
            "Local LLM Runtime (llama-server CUDA 12.4 - NVIDIA)",
            "NVIDIA TURBO (~766 MB)",
            "Optional NVIDIA CUDA 12.4 runtime + cuBLAS for max offline LLM speed.",
            ModelKind::llama_runtime,
            "llama-runtime-cuda-win-x64.zip",
            "github://ggml-org/llama.cpp/cuda",
            "llama-cudart-win-x64.zip",
            "github://ggml-org/llama.cpp/cudart",
            766000000,
            false, false, false,
        },
        {
            "llama-runtime-cuda13",
            "Local LLM Runtime (llama-server CUDA 13 - RTX 40/50)",
            "NVIDIA CUDA 13 (~661 MB)",
            "Latest NVIDIA CUDA 13 runtime + cuBLAS for modern RTX 40/50 drivers.",
            ModelKind::llama_runtime,
            "llama-runtime-cuda13-win-x64.zip",
            "github://ggml-org/llama.cpp/cuda13",
            "llama-cudart13-win-x64.zip",
            "github://ggml-org/llama.cpp/cudart13",
            661000000,
            false, false, false,
        },
        {
            "llama-runtime-cpu",
            "Local LLM Runtime (llama-server CPU-only)",
            "CPU ENGINE (~25 MB)",
            "Official llama.cpp CPU-only server binary for older machines without Vulkan.",
            ModelKind::llama_runtime,
            "llama-runtime-win-cpu-x64.zip",
            "github://ggml-org/llama.cpp/cpu",
            {}, {},
            25500000,
            true, false, false,
        },
        {
            "sherpa-runtime",
            "Sherpa-ONNX Audio Runtime (Windows x64)",
            "MODERN AUDIO + TTS (~8.2 MB)",
            "ONNX runtime DLLs enabling local neural TTS (Supertonic/Kokoro/Piper), TEN VAD (16 ms), GTCRN denoiser, SenseVoiceSmall, Parakeet & Moonshine.",
            ModelKind::sherpa_runtime,
            "sherpa-onnx-win-x64-shared.tar.bz2",
            "github://k2-fsa/sherpa-onnx/win-x64-shared",
            {}, {},
            8551938ULL,
            false, false, false,
        },
        {
            "aivisspeech-engine",
            "AivisSpeech Engine 1.3.1 (Natural JA · ONNX GPU/CPU)",
            "BEST JA TTS (~222 MB)",
            "Style-Bert-VITS2 ONNX Japanese neural TTS (44.1 kHz on :10101); supports 100s of cute anime voices from AivisHub via managed GPU sidecar.",
            ModelKind::tts_server,
            "AivisSpeech-Engine-Windows-x64-1.3.1.7z.001",
            "https://github.com/Aivis-Project/AivisSpeech-Engine/releases/download/1.3.1/AivisSpeech-Engine-Windows-x64-1.3.1.7z.001",
            {}, {},
            232904630ULL,
            false, false, false,
            "ja",
        },
        {
            "voicevox-engine",
            "VOICEVOX Engine 0.26.2 (30+ Cute Anime JA · ONNX DirectML)",
            "ANIME JA ONNX (~1.8 GB)",
            "Official ONNX DirectML Japanese anime character voice server (:50021) with Zundamon, Kasukabe Tsumugi, Shikoku Metan, Amehare Hau & 100+ styles.",
            ModelKind::tts_server,
            "voicevox_engine-windows-directml-0.26.2.7z.001",
            "https://github.com/VOICEVOX/voicevox_engine/releases/download/0.26.2/voicevox_engine-windows-directml-0.26.2.7z.001",
            {}, {},
            1903367709ULL,
            false, false, false,
            "ja",
        },
        {
            "gptsovits-engine",
            "GPT-SoVITS v2Pro (Anime ZH/JA/EN · GPU)",
            "ANIME CLONE (~7.6 GB)",
            "Portable Windows GPT-SoVITS v2Pro package (embedded Python + CUDA + api_v2.py on :9880); best for Chinese/Japanese anime character voices.",
            ModelKind::tts_server,
            "GPT-SoVITS-v2pro-20250604.7z",
            "https://huggingface.co/lj1995/GPT-SoVITS-windows-package/resolve/main/GPT-SoVITS-v2pro-20250604.7z",
            {}, {},
            8185086602ULL,
            false, false, false,
            "zh,ja,en,ko",
        },
        {
            "fish-speech-engine",
            "Fish Speech 1.5 (Multilingual Voice Clone · GPU)",
            "ZERO-SHOT CLONE (~1.5 GB+)",
            "Auto-sets up isolated Python 3.12 + PyTorch + Fish Speech 1.5 weights (:8080/v1/tts) via standalone uv; zero manual Python setup required.",
            ModelKind::tts_server,
            "uv-x86_64-pc-windows-msvc.zip",
            "https://github.com/astral-sh/uv/releases/download/0.13.13/uv-x86_64-pc-windows-msvc.zip",
            "fish-speech-v1.5.1.zip",
            "https://github.com/fishaudio/fish-speech/archive/refs/tags/v1.5.1.zip",
            22000000ULL,
            false, false, false,
            "zh,ja,en,ko,fr,de,ar,es",
        },
        {
            "plamo-3-translate-0.8b-q4",
            "PLaMo 3 Translate 0.8B (Q4_K_M)",
            "ULTRA-FAST JA (~547 MB)",
            "Preferred Networks tiny 0.8B Japanese-focused translator (53 langs); instant on CPU with 0 VRAM impact.",
            ModelKind::local_llm_gguf,
            "plamo-3-translate-0.8b-Q4_K_M.gguf",
            "https://huggingface.co/pfnet/plamo-3-translate-0.8b-GGUF/resolve/main/plamo-3-translate-0.8b-Q4_K_M.gguf",
            {}, {},
            573126848ULL,
            false, false, false,
            {},
        },
        {
            "plamo-3-translate-2b-q4",
            "PLaMo 3 Translate 2B (Q4_K_M)",
            "BEST LOCAL JA (~1.68 GB)",
            "Preferred Networks 2B Japanese-focused translator (53 langs); beats TranslateGemma & HY-MT on JA, fast on CPU or GPU.",
            ModelKind::local_llm_gguf,
            "plamo-3-translate-2b-Q4_K_M.gguf",
            "https://huggingface.co/pfnet/plamo-3-translate-2b-GGUF/resolve/main/plamo-3-translate-2b-Q4_K_M.gguf",
            {}, {},
            1807203040ULL,
            false, false, false,
        },
        {
            "plamo-3-translate-8b-q4",
            "PLaMo 3 Translate 8B (Q4_K_M)",
            "FLAGSHIP JA (~4.92 GB)",
            "Preferred Networks 8B Japanese-focused translator (53 langs); top local Japanese nuance (CPU or partial GPU layers).",
            ModelKind::local_llm_gguf,
            "plamo-3-translate-8b-Q4_K_M.gguf",
            "https://huggingface.co/pfnet/plamo-3-translate-8b-GGUF/resolve/main/plamo-3-translate-8b-Q4_K_M.gguf",
            {}, {},
            5280445728ULL,
            false, false, false,
        },
        {
            "hymt3-1.8b-q4",
            "HY-MT3 1.8B (Q4_K_M)",
            "RECOMMENDED (~1.26 GB)",
            "Tencent 2026 Gen-3 dedicated translator (102 langs); 30% faster & stronger game/VRChat slang than HY-MT1.5.",
            ModelKind::local_llm_gguf,
            "Hy-MT3-1.8B-Q4_K_M.gguf",
            "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF/resolve/main/Hy-MT3-1.8B-Q4_K_M.gguf",
            {}, {},
            1348432160ULL,
            true, true, true,
        },
        {
            "hymt3-1.8b-q8",
            "HY-MT3 1.8B (Q8_0)",
            "SHARP 102-LANG (~1.78 GB)",
            "8-bit Tencent HY-MT3 1.8B (102 langs); higher precision dedicated MT with minimal VRAM footprint.",
            ModelKind::local_llm_gguf,
            "Hy-MT3-1.8B-Q8_0.gguf",
            "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF/resolve/main/Hy-MT3-1.8B-Q8_0.gguf",
            {}, {},
            1908528448ULL,
            false, false, false,
        },
        {
            "tiny-aya-global-q4",
            "Tiny Aya Global 3.35B (Q4_K_M)",
            "70+ LANGS (~2.00 GB)",
            "Cohere Labs 2026 compact 70-language model; excels on Thai, Vietnamese, Arabic, Hindi, Hebrew & EU/CJK.",
            ModelKind::local_llm_gguf,
            "tiny-aya-global-q4_k_m.gguf",
            "https://huggingface.co/CohereLabs/tiny-aya-global-GGUF/resolve/main/tiny-aya-global-q4_k_m.gguf",
            {}, {},
            2143977056ULL,
            false, false, false,
        },
        {
            "gemma-4-e2b-it-q4",
            "Gemma 4 E2B IT (Q4_0)",
            "NEW GEMMA 4 (~2.65 GB)",
            "Google 2026 Gemma 4 edge model; natural conversational phrasing & slang across 140+ languages.",
            ModelKind::local_llm_gguf,
            "gemma-4-E2B-it-Q4_0.gguf",
            "https://huggingface.co/ggml-org/gemma-4-E2B-it-GGUF/resolve/main/gemma-4-E2B-it-Q4_0.gguf",
            {}, {},
            2841481184ULL,
            false, false, false,
        },
        {
            "gemma-4-e4b-it-q4",
            "Gemma 4 E4B IT (Q4_0)",
            "GEMMA 4 4B (~4.28 GB)",
            "Google 2026 Gemma 4 E4B edge model; stronger conversational nuance, idioms & back-check across 140+ languages (8+ GB VRAM).",
            ModelKind::local_llm_gguf,
            "gemma-4-E4B-it-Q4_0.gguf",
            "https://huggingface.co/ggml-org/gemma-4-E4B-it-GGUF/resolve/main/gemma-4-E4B-it-Q4_0.gguf",
            {}, {},
            4590807392ULL,
            false, false, false,
        },
        {
            "hymt3-7b-q4",
            "HY-MT3 7B (Q4_K_M)",
            "FLAGSHIP 102-LANG (~4.79 GB)",
            "Tencent 2026 7B Gen-3 dedicated translator (102 langs); top offline game & slang localization.",
            ModelKind::local_llm_gguf,
            "Hy-MT3-7B-Q4_K_M.gguf",
            "https://huggingface.co/tencent/Hy-MT3-7B-GGUF/resolve/main/Hy-MT3-7B-Q4_K_M.gguf",
            {}, {},
            5145531232ULL,
            false, false, false,
        },
        {
            "hymt3-30b-a3b-q4",
            "HY-MT3 30B-A3B MoE (Q4_K_M)",
            "ULTRA MoE 3B-ACT (~18.2 GB)",
            "Tencent 2026 flagship 102-language Mixture-of-Experts translator (only 3B active params per token! Best for 24 GB VRAM / 32 GB RAM).",
            ModelKind::local_llm_gguf,
            "Hy-MT3-30B-A3B-Q4_K_M.gguf",
            "https://huggingface.co/tencent/Hy-MT3-30B-A3B-GGUF/resolve/main/Hy-MT3-30B-A3B-Q4_K_M.gguf",
            {}, {},
            19502694048ULL,
            false, false, false,
        },
        {
            "qwen3.5-0.8b-q4",
            "Qwen3.5 0.8B (Q4_K_M)",
            "ULTRA-LIGHT CPU (~508 MB)",
            "Alibaba 2026 tiny 0.8B multilingual chat model; sub-second 0-VRAM CPU translation across 100+ languages.",
            ModelKind::local_llm_gguf,
            "Qwen3.5-0.8B-Q4_K_M.gguf",
            "https://huggingface.co/unsloth/Qwen3.5-0.8B-GGUF/resolve/main/Qwen3.5-0.8B-Q4_K_M.gguf",
            {}, {},
            532517120ULL,
            false, false, false,
        },
        {
            "qwen3.5-2b-q4",
            "Qwen3.5 2B (Q4_K_M)",
            "NEW COMPACT (~1.19 GB)",
            "Alibaba 2026 compact multilingual chat model; fast casual phrasing & slang on CPU or low VRAM.",
            ModelKind::local_llm_gguf,
            "Qwen3.5-2B-Q4_K_M.gguf",
            "https://huggingface.co/unsloth/Qwen3.5-2B-GGUF/resolve/main/Qwen3.5-2B-Q4_K_M.gguf",
            {}, {},
            1280835840ULL,
            false, false, false,
        },
        {
            "qwen3.5-4b-q4",
            "Qwen3.5 4B (Q4_K_M)",
            "NEW CONVERSATIONAL (~2.55 GB)",
            "Alibaba 2026 4B multilingual model; strong casual VRChat tone, slang, glossary & back-check (~3 GB VRAM).",
            ModelKind::local_llm_gguf,
            "Qwen3.5-4B-Q4_K_M.gguf",
            "https://huggingface.co/unsloth/Qwen3.5-4B-GGUF/resolve/main/Qwen3.5-4B-Q4_K_M.gguf",
            {}, {},
            2740937888ULL,
            false, false, false,
        },
        {
            "qwen3.5-9b-q4",
            "Qwen3.5 9B (Q4_K_M)",
            "NEW FLAGSHIP (~5.29 GB)",
            "Alibaba 2026 9B multilingual flagship; top offline conversational nuance (8-12 GB VRAM or hybrid).",
            ModelKind::local_llm_gguf,
            "Qwen3.5-9B-Q4_K_M.gguf",
            "https://huggingface.co/unsloth/Qwen3.5-9B-GGUF/resolve/main/Qwen3.5-9B-Q4_K_M.gguf",
            {}, {},
            5680522464ULL,
            false, false, false,
        },
        {
            "tts-supertonic-3-int8",
            "Supertonic 3 Multilingual TTS (INT8)",
            "ALL-IN-ONE 24+ LANGS (~123 MB)",
            "All-in-one CPU neural TTS for 24+ languages (EN, JA, KO, RU, EU, AR, HI, VI, TR, UK) with 10 voices (F1-F5/M1-M5), 44.1 kHz studio audio, sentence streaming & 0 VRAM.",
            ModelKind::tts_model,
            "sherpa-onnx-supertonic-3-tts-int8-2026-05-11.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/sherpa-onnx-supertonic-3-tts-int8-2026-05-11.tar.bz2",
            {}, {},
            128774318ULL,
            true, true, true,
            "en,ko,ja,ar,cs,da,de,el,es,fi,fr,hi,hu,id,it,nl,pl,pt,ro,ru,sv,tr,uk,vi",
        },
        {
            "tts-piper-zh-xiaoya",
            "Piper XiaoYa Chinese (FP32 Fast)",
            "FASTEST ZH (~58 MB)",
            "Ultra-fast (~297 ms, 0.07x RTF) clean FP32 Mandarin female voice (zero INT8 hiss) with built-in Chinese lexicon & normalizers (0 VRAM).",
            ModelKind::tts_model,
            "vits-piper-zh_CN-xiao_ya-medium.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/vits-piper-zh_CN-xiao_ya-medium.tar.bz2",
            {}, {},
            60462944ULL,
            true, true, true,
            "zh",
        },
        {
            "tts-piper-zh-chaowen",
            "Piper Chaowen Male Chinese (FP32 Fast)",
            "FAST MALE ZH (~58 MB)",
            "Ultra-fast (~300 ms, 0.07x RTF) clean FP32 Mandarin male voice (zero INT8 hiss) with built-in Chinese lexicon & normalizers (0 VRAM).",
            ModelKind::tts_model,
            "vits-piper-zh_CN-chaowen-medium.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/vits-piper-zh_CN-chaowen-medium.tar.bz2",
            {}, {},
            60443846ULL,
            false, false, false,
            "zh",
        },
        {
            "tts-mms-th",
            "Meta MMS Thai TTS (VITS)",
            "THAI LOCAL (~103 MB)",
            "Native offline Thai neural TTS (character-level VITS, zero external phonemizer, 0 VRAM); fills Thai coverage alongside Supertonic 3.",
            ModelKind::tts_model,
            "vits-mms-tha.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/vits-mms-tha.tar.bz2",
            {}, {},
            107763751ULL,
            false, false, false,
            "th",
        },
        {
            "tts-kokoro-v1_1-zh-en",
            "Kokoro v1.1 Chinese + English (103 Voices FP32)",
            "103 VOICES ZH+EN (~348 MB)",
            "Studio-quality 103-voice FP32 Mandarin + English TTS with built-in lexicons & streaming chunks (~1.0 s TTFA at 4 threads; 3.3x faster than Kokoro INT8 on x86, 0 VRAM).",
            ModelKind::tts_model,
            "kokoro-multi-lang-v1_1.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/kokoro-multi-lang-v1_1.tar.bz2",
            {}, {},
            364855331ULL,
            false, false, false,
            "zh,en",
        },
        {
            "tts-melo-zh-en",
            "MeloTTS Chinese + English (44.1 kHz Female)",
            "BRIGHT ZH+EN (~159 MB)",
            "MyShell MeloTTS 44.1 kHz bright youthful Mandarin + English female voice with built-in lexicon & FST normalizers (0 VRAM).",
            ModelKind::tts_model,
            "vits-melo-tts-zh_en.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/vits-melo-tts-zh_en.tar.bz2",
            {}, {},
            167006755ULL,
            false, false, false,
            "zh,en",
        },
    };
    refresh_install_cache();
}

ModelManager::~ModelManager()
{
    cancel_all_downloads();
}

const ModelCatalogEntry* ModelManager::find(std::string_view id) const noexcept
{
    for (const auto& e : catalog_) {
        if (e.id == id) { return &e; }
    }
    return nullptr;
}

std::string ModelManager::path_for(const ModelCatalogEntry& e) const
{
    if (e.kind == ModelKind::llama_runtime) {
        return llama_server_exe_path();
    }
    if (e.kind == ModelKind::sherpa_runtime) {
        return sherpa_dll_path();
    }
    if (e.kind == ModelKind::tts_server) {
        return paths::join(paths::models_dir(), e.id);
    }
    if ((e.kind == ModelKind::whisper_asr || e.kind == ModelKind::tts_model) && is_archive_file(e.filename)) {
        return paths::join(paths::models_dir(), e.id);
    }
    return paths::join(paths::models_dir(), e.filename);
}

std::string ModelManager::path_for_id(std::string_view id) const
{
    if (const auto* e = find(id)) { return path_for(*e); }
    return {};
}

std::string ModelManager::extra_path_for_id(std::string_view id) const
{
    if (const auto* e = find(id); e != nullptr && !e->extra_filename.empty()) {
        return paths::join(paths::models_dir(), e->extra_filename);
    }
    return {};
}

std::string ModelManager::llama_server_exe_path() const
{
    return paths::join(paths::llama_runtime_dir(), "llama-server.exe");
}

std::string ModelManager::probe_sherpa_dll_uncached() const
{
    std::error_code ec;
    const auto      root = std::filesystem::path{text::widen(paths::sherpa_runtime_dir())};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_regular_file(ec)) { continue; }
        const std::string fn = text::to_lower_ascii(text::narrow(entry.path().filename().wstring()));
        if (fn == "sherpa-onnx-c-api.dll") {
            return text::narrow(entry.path().wstring());
        }
    }
    return {};
}

std::string ModelManager::probe_aivisspeech_exe_uncached() const
{
    std::error_code ec;
    const auto      root = std::filesystem::path{text::widen(paths::join(paths::models_dir(), "aivisspeech-engine"))};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }
    const std::filesystem::path direct_paths[] = {
        root / L"Windows-x64" / L"run.exe",
        root / L"run.exe",
    };
    for (const auto& p : direct_paths) {
        if (std::filesystem::is_regular_file(p, ec)) {
            return text::narrow(p.wstring());
        }
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_regular_file(ec)) { continue; }
        const std::string fn = text::to_lower_ascii(text::narrow(entry.path().filename().wstring()));
        if (fn == "run.exe") {
            return text::narrow(entry.path().wstring());
        }
    }
    return {};
}

std::string ModelManager::probe_voicevox_exe_uncached() const
{
    std::error_code ec;
    const auto      root = std::filesystem::path{text::widen(paths::join(paths::models_dir(), "voicevox-engine"))};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }
    const std::filesystem::path direct_paths[] = {
        root / L"windows-directml" / L"run.exe",
        root / L"vv-engine" / L"run.exe",
        root / L"run.exe",
    };
    for (const auto& p : direct_paths) {
        if (std::filesystem::is_regular_file(p, ec)) {
            return text::narrow(p.wstring());
        }
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (!entry.is_regular_file(ec)) { continue; }
        const std::string fn = text::to_lower_ascii(text::narrow(entry.path().filename().wstring()));
        if (fn == "run.exe") {
            return text::narrow(entry.path().wstring());
        }
    }
    return {};
}

std::pair<std::string, std::string> ModelManager::probe_gptsovits_uncached() const
{
    std::error_code ec;
    const auto      root = std::filesystem::path{text::widen(paths::join(paths::models_dir(), "gptsovits-engine"))};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }

    auto check_dir = [&](const std::filesystem::path& dir) -> std::pair<std::string, std::string> {
        const auto py  = dir / L"runtime" / L"python.exe";
        const auto api = dir / L"api_v2.py";
        if (std::filesystem::is_regular_file(py, ec) && std::filesystem::is_regular_file(api, ec)) {
            return {text::narrow(py.wstring()), text::narrow(dir.wstring())};
        }
        return {};
    };

    if (auto hit = check_dir(root); !hit.first.empty()) { return hit; }
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (!entry.is_directory(ec)) { continue; }
        if (auto hit = check_dir(entry.path()); !hit.first.empty()) { return hit; }
    }
    return {};
}

std::pair<std::string, std::string> ModelManager::probe_fish_speech_uncached() const
{
    std::error_code ec;
    const auto      root = std::filesystem::path{text::widen(paths::join(paths::models_dir(), "fish-speech-engine"))};
    if (!std::filesystem::is_directory(root, ec)) { return {}; }

    auto check_dir = [&](const std::filesystem::path& dir) -> std::pair<std::string, std::string> {
        const auto py   = dir / L".venv" / L"Scripts" / L"python.exe";
        const auto ckpt = dir / L"checkpoints" / L"fish-speech-1.5" / L"model.pth";
        const auto api  = dir / L"tools" / L"api_server.py";
        if (std::filesystem::is_regular_file(py, ec) &&
            std::filesystem::is_regular_file(ckpt, ec) &&
            std::filesystem::is_regular_file(api, ec)) {
            return {text::narrow(py.wstring()), text::narrow(dir.wstring())};
        }
        return {};
    };

    if (auto hit = check_dir(root); !hit.first.empty()) { return hit; }
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (!entry.is_directory(ec)) { continue; }
        if (auto hit = check_dir(entry.path()); !hit.first.empty()) { return hit; }
    }
    return {};
}

bool ModelManager::is_tts_enabled_sherpa_path(std::string_view dll_path) noexcept
{
    if (dll_path.empty()) { return false; }
    // Legacy `-no-tts-lib` archives extract under a `-no-tts-lib` directory and disable OfflineTts.
    const std::string lo = text::to_lower_ascii(dll_path);
    return lo.find("-no-tts") == std::string::npos;
}

bool ModelManager::probe_sherpa_has_tts_uncached(std::string_view dll) const
{
    if (dll.empty()) { return false; }
    if (!is_tts_enabled_sherpa_path(dll)) { return false; }

    std::error_code ec;
    const auto      vf = std::filesystem::path{text::widen(paths::join(paths::sherpa_runtime_dir(), "variant.txt"))};
    if (std::filesystem::is_regular_file(vf, ec)) {
        FILE* f = nullptr;
        _wfopen_s(&f, vf.c_str(), L"rb");
        if (f != nullptr) {
            char              buf[64]{};
            const std::size_t nr = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            const std::string_view tag = text::trim(std::string_view{buf, nr});
            return tag == "full-tts";
        }
    }
    return true;
}

std::string ModelManager::sherpa_dll_path() const
{
    const std::lock_guard lock{mu_};
    return cached_sherpa_dll_path_;
}

std::string ModelManager::aivisspeech_exe_path() const
{
    const std::lock_guard lock{mu_};
    return cached_aivis_exe_path_;
}

std::string ModelManager::voicevox_exe_path() const
{
    const std::lock_guard lock{mu_};
    return cached_voicevox_exe_path_;
}

std::string ModelManager::gptsovits_exe_path() const
{
    const std::lock_guard lock{mu_};
    return cached_gptsovits_exe_path_;
}

std::string ModelManager::gptsovits_root_dir() const
{
    const std::lock_guard lock{mu_};
    return cached_gptsovits_root_dir_;
}

std::string ModelManager::fish_speech_exe_path() const
{
    const std::lock_guard lock{mu_};
    return cached_fish_exe_path_;
}

std::string ModelManager::fish_speech_root_dir() const
{
    const std::lock_guard lock{mu_};
    return cached_fish_root_dir_;
}

bool ModelManager::sherpa_runtime_has_tts() const
{
    const std::lock_guard lock{mu_};
    return cached_sherpa_has_tts_;
}

ModelManager::CachedInstallInfo ModelManager::probe_install_uncached(const ModelCatalogEntry& e) const
{
    CachedInstallInfo info{};
    std::error_code   ec;
    if (e.kind == ModelKind::sherpa_runtime) {
        const std::string dll = probe_sherpa_dll_uncached();
        if (dll.empty()) { return info; }
        info.installed = true;
        const auto dir = std::filesystem::path{text::widen(paths::sherpa_runtime_dir())};
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec)) { info.size_bytes += entry.file_size(ec); }
        }
        return info;
    }
    if (e.kind == ModelKind::tts_server) {
        std::string exe;
        if (e.id == "aivisspeech-engine") {
            exe = probe_aivisspeech_exe_uncached();
        } else if (e.id == "voicevox-engine") {
            exe = probe_voicevox_exe_uncached();
        } else if (e.id == "gptsovits-engine") {
            exe = probe_gptsovits_uncached().first;
        } else if (e.id == "fish-speech-engine") {
            exe = probe_fish_speech_uncached().first;
        }
        if (exe.empty()) { return info; }
        info.installed  = true;
        info.size_bytes = e.expected_bytes;
        return info;
    }
    if ((e.kind == ModelKind::whisper_asr || e.kind == ModelKind::tts_model) && is_archive_file(e.filename)) {
        const auto dir = std::filesystem::path{text::widen(path_for(e))};
        if (!std::filesystem::is_directory(dir, ec)) { return info; }
        bool has_model = false;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) { continue; }
            info.size_bytes += entry.file_size(ec);
            const std::string fn = text::to_lower_ascii(text::narrow(entry.path().filename().wstring()));
            if (fn.ends_with(".onnx") || fn.ends_with(".ort")) { has_model = true; }
        }
        info.installed = has_model;
        return info;
    }

    const auto p = std::filesystem::path{text::widen(path_for(e))};
    if (!(std::filesystem::is_regular_file(p, ec) && std::filesystem::file_size(p, ec) > 0)) {
        return info;
    }
    if (e.kind == ModelKind::llama_runtime) {
        const auto vf = std::filesystem::path{text::widen(paths::join(paths::llama_runtime_dir(), "variant.txt"))};
        if (std::filesystem::is_regular_file(vf, ec)) {
            FILE* f = nullptr;
            _wfopen_s(&f, vf.c_str(), L"rb");
            if (f != nullptr) {
                char buf[128]{};
                const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
                std::fclose(f);
                if (text::trim(std::string_view{buf, n}) != e.id) {
                    return info;
                }
            }
        }
        info.installed = true;
        const auto dir = std::filesystem::path{text::widen(paths::llama_runtime_dir())};
        if (std::filesystem::is_directory(dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (entry.is_regular_file(ec)) { info.size_bytes += entry.file_size(ec); }
            }
        }
        return info;
    }
    if (!e.extra_filename.empty()) {
        const auto ep = std::filesystem::path{text::widen(paths::join(paths::models_dir(), e.extra_filename))};
        if (!(std::filesystem::is_regular_file(ep, ec) && std::filesystem::file_size(ep, ec) > 0)) {
            return info;
        }
        info.installed  = true;
        info.size_bytes = std::filesystem::file_size(p, ec) + std::filesystem::file_size(ep, ec);
        return info;
    }
    info.installed  = true;
    info.size_bytes = std::filesystem::file_size(p, ec);
    return info;
}

void ModelManager::refresh_install_cache() const
{
    std::string sherpa_dll = probe_sherpa_dll_uncached();
    const bool  sherpa_tts = probe_sherpa_has_tts_uncached(sherpa_dll);
    std::string aivis_exe  = probe_aivisspeech_exe_uncached();
    std::string vv_exe     = probe_voicevox_exe_uncached();
    auto        gsv        = probe_gptsovits_uncached();
    auto        fish       = probe_fish_speech_uncached();

    std::unordered_map<std::string, CachedInstallInfo> fresh;
    fresh.reserve(catalog_.size());
    for (const auto& e : catalog_) {
        fresh.emplace(e.id, probe_install_uncached(e));
    }
    const std::lock_guard lock{mu_};
    cached_sherpa_dll_path_    = std::move(sherpa_dll);
    cached_sherpa_has_tts_     = sherpa_tts;
    cached_aivis_exe_path_     = std::move(aivis_exe);
    cached_voicevox_exe_path_  = std::move(vv_exe);
    cached_gptsovits_exe_path_ = std::move(gsv.first);
    cached_gptsovits_root_dir_ = std::move(gsv.second);
    cached_fish_exe_path_     = std::move(fish.first);
    cached_fish_root_dir_     = std::move(fish.second);
    install_cache_            = std::move(fresh);
}

bool ModelManager::is_installed(std::string_view id) const
{
    const std::lock_guard lock{mu_};
    if (auto it = install_cache_.find(std::string{id}); it != install_cache_.end()) {
        return it->second.installed;
    }
    return false;
}

bool ModelManager::is_asr_runnable(std::string_view id) const
{
    const auto* e = find(id);
    if (e == nullptr || e->kind != ModelKind::whisper_asr) { return false; }
    if (!is_installed(id)) { return false; }
    if (id.starts_with("qwen3-asr-")) {
        return is_installed("llama-runtime-vulkan") ||
               is_installed("llama-runtime-cuda") ||
               is_installed("llama-runtime-cuda13") ||
               is_installed("llama-runtime-cpu");
    }
    if (id.starts_with("sherpa-")) {
        return is_installed("sherpa-runtime");
    }
    return true;
}

bool ModelManager::is_tts_runnable(std::string_view id) const
{
    const auto* e = find(id);
    if (e == nullptr || e->kind != ModelKind::tts_model) { return false; }
    return is_installed(id) && sherpa_runtime_has_tts();
}

std::string resolve_tts_model_for_language(
    const std::vector<ModelCatalogEntry>&           catalog,
    std::string_view                                lang_code,
    std::string_view                                preferred_id,
    const std::function<bool(std::string_view id)>& is_runnable)
{
    const std::string_view eff_lang = (lang_code == "zh-tw") ? std::string_view{"zh"} : lang_code;
    const auto             find_entry = [&](std::string_view id) -> const ModelCatalogEntry* {
        if (id.empty()) { return nullptr; }
        for (const auto& e : catalog) {
            if (e.id == id && e.kind == ModelKind::tts_model) { return &e; }
        }
        return nullptr;
    };
    const auto supports = [&](const ModelCatalogEntry& e) -> bool {
        return e.supports_language(lang_code) || (!eff_lang.empty() && e.supports_language(eff_lang));
    };

    if (const auto* pref = find_entry(preferred_id);
        pref != nullptr && supports(*pref) && is_runnable(pref->id)) {
        return pref->id;
    }

    const ModelCatalogEntry* best_runnable = nullptr;
    int                      best_score    = -1;
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        const auto& e = catalog[i];
        if (e.kind != ModelKind::tts_model || !supports(e) || !is_runnable(e.id)) { continue; }
        int score = 1000 - static_cast<int>(i);
        if (e.recommended_balanced || e.recommended_high) { score += 500; }
        if (score > best_score) {
            best_score    = score;
            best_runnable = &e;
        }
    }
    if (best_runnable != nullptr) { return best_runnable->id; }

    if (const auto* pref = find_entry(preferred_id); pref != nullptr && supports(*pref)) {
        return pref->id;
    }
    for (const auto& e : catalog) {
        if (e.kind == ModelKind::tts_model && supports(e) && (e.recommended_balanced || e.recommended_high)) {
            return e.id;
        }
    }
    for (const auto& e : catalog) {
        if (e.kind == ModelKind::tts_model && supports(e)) { return e.id; }
    }
    return {};
}

std::string ModelManager::resolve_tts_model(std::string_view lang_code, std::string_view preferred_id) const
{
    return resolve_tts_model_for_language(catalog_, lang_code, preferred_id,
                                          [this](std::string_view id) { return is_tts_runnable(id); });
}

std::string resolve_asr_model_for_language(
    const std::vector<ModelCatalogEntry>&           catalog,
    std::string_view                                lang_code,
    std::string_view                                preferred_id,
    std::string_view                                fallback_id,
    const std::function<bool(std::string_view id)>& is_runnable)
{
    const auto find_entry = [&](std::string_view id) -> const ModelCatalogEntry* {
        if (id.empty()) { return nullptr; }
        for (const auto& e : catalog) {
            if (e.id == id && e.kind == ModelKind::whisper_asr) { return &e; }
        }
        return nullptr;
    };
    const auto usable = [&](std::string_view id) -> bool {
        const auto* e = find_entry(id);
        return e != nullptr && e->supports_language(lang_code) && is_runnable(id);
    };

    if (usable(preferred_id)) { return std::string{preferred_id}; }
    if (usable(fallback_id))  { return std::string{fallback_id}; }

    const auto& lang = find_language(lang_code);
    if (usable(lang.recommended_asr_id)) { return std::string{lang.recommended_asr_id}; }

    const ModelCatalogEntry* best       = nullptr;
    int                      best_score = -1;
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        const auto& e = catalog[i];
        if (e.kind != ModelKind::whisper_asr || !e.supports_language(lang_code) || !is_runnable(e.id)) {
            continue;
        }
        int score = 0;
        if (!e.supported_lang.empty()) {
            score = 2000 - static_cast<int>(i);
        } else if (e.id == "qwen3-asr-1.7b-q8") {
            score = 1500;
        } else if (e.id == "qwen3-asr-0.6b-q8") {
            score = 1400;
        } else {
            score = 1000 - static_cast<int>(i);
        }
        if (score > best_score) {
            best_score = score;
            best       = &e;
        }
    }
    if (best != nullptr) { return best->id; }

    if (const auto* pref = find_entry(preferred_id); pref != nullptr && pref->supports_language(lang_code)) {
        return pref->id;
    }
    return std::string{lang.recommended_asr_id};
}

std::string ModelManager::resolve_asr_model(std::string_view lang_code,
                                            std::string_view preferred_id,
                                            std::string_view fallback_id) const
{
    return resolve_asr_model_for_language(catalog_, lang_code, preferred_id, fallback_id,
                                          [this](std::string_view id) { return is_asr_runnable(id); });
}

std::uint64_t ModelManager::installed_size_bytes(std::string_view id) const
{
    const std::lock_guard lock{mu_};
    if (auto it = install_cache_.find(std::string{id}); it != install_cache_.end()) {
        return it->second.size_bytes;
    }
    return 0;
}

bool ModelManager::start_download(std::string_view id,
                                  std::function<void()> on_wake,
                                  std::function<void(std::string id, bool ok)> on_finished)
{
    const ModelCatalogEntry* e = find(id);
    if (!e) { return false; }

    std::shared_ptr<DownloadTask> prev_to_join;
    auto                          task = std::make_shared<DownloadTask>();
    task->ctrl                         = std::make_shared<CancelableDownload>();
    task->snap                         = {
        .entry_id    = e->id,
        .entry_name  = e->name,
        .state       = DownloadState::downloading,
        .bytes_done  = 0,
        .bytes_total = e->expected_bytes,
        .error       = {},
    };

    {
        const std::lock_guard lock{mu_};
        if (auto it = tasks_.find(e->id); it != tasks_.end()) {
            const auto st = it->second->snap.state;
            if (st == DownloadState::downloading || st == DownloadState::extracting) {
                return false;
            }
            prev_to_join = std::move(it->second);
            tasks_.erase(it);
        }
        // Only allow one llama-server runtime variant to write into paths::llama_runtime_dir() at once.
        if (e->kind == ModelKind::llama_runtime) {
            for (const auto& [other_id, other_task] : tasks_) {
                const auto st = other_task->snap.state;
                if ((st == DownloadState::downloading || st == DownloadState::extracting)) {
                    if (const auto* oe = find(other_id); oe && oe->kind == ModelKind::llama_runtime) {
                        return false;
                    }
                }
            }
        }
        tasks_.emplace(e->id, task);
    }

    if (prev_to_join && prev_to_join->worker.joinable()) {
        prev_to_join->worker.join();
    }

    const ModelCatalogEntry copy = *e;
    if (on_wake) { on_wake(); }

    task->worker = std::jthread{[this, copy, task, on_wake = std::move(on_wake), on_finished = std::move(on_finished)] {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        log::info("MODELS", "Starting download: {}", copy.name);

        std::string resolved_url   = resolve_special_url(copy.url);
        std::string resolved_extra = copy.extra_url.empty() ? std::string{} : resolve_special_url(copy.extra_url);
        if (copy.id == "gptsovits-engine") {
            const auto sys = probe_system_info();
            if (is_nvidia_blackwell_gpu(sys.gpu_name)) {
                resolved_url = "https://huggingface.co/lj1995/GPT-SoVITS-windows-package/resolve/main/GPT-SoVITS-v2pro-20250604-nvidia50.7z";
                log::info("MODELS", "Detected NVIDIA RTX 50-series GPU ({}); selecting Blackwell GPT-SoVITS package", sys.gpu_name);
            }
        }

        if (resolved_url.empty() || (!copy.extra_url.empty() && resolved_extra.empty())) {
            {
                const std::lock_guard lock{mu_};
                task->snap.state = DownloadState::failed;
                task->snap.error = "Could not resolve download URL (check internet connection)";
            }
            log::error("MODELS", "Failed to resolve URL for {}", copy.name);
            if (on_finished) { on_finished(copy.id, false); }
            if (on_wake) { on_wake(); }
            return;
        }

        const bool is_archive_model = (copy.kind == ModelKind::llama_runtime ||
                                       copy.kind == ModelKind::sherpa_runtime ||
                                       copy.kind == ModelKind::tts_server ||
                                       ((copy.kind == ModelKind::whisper_asr || copy.kind == ModelKind::tts_model) &&
                                        is_archive_file(copy.filename)));
        const std::string dest_path = is_archive_model
            ? paths::join(paths::models_dir(), copy.filename)
            : path_for(copy);
        const std::string extra_dest = copy.extra_filename.empty()
            ? std::string{}
            : paths::join(paths::models_dir(), copy.extra_filename);

        auto dr = http_download_file(
            resolved_url, dest_path,
            [&](std::uint64_t done, std::uint64_t total) {
                {
                    const std::lock_guard lock{mu_};
                    task->snap.bytes_done = done;
                    if (total > 0) {
                        task->snap.bytes_total = copy.extra_url.empty()
                            ? total
                            : (std::max)(copy.expected_bytes, total);
                    }
                }
                if (on_wake) { on_wake(); }
            },
            *task->ctrl, 30000);

        const std::uint64_t first_bytes = dr.bytes_written;
        if (dr.ok && !resolved_extra.empty()) {
            dr = http_download_file(
                resolved_extra, extra_dest,
                [&](std::uint64_t done, std::uint64_t total) {
                    {
                        const std::lock_guard lock{mu_};
                        task->snap.bytes_done = first_bytes + done;
                        if (total > 0) { task->snap.bytes_total = first_bytes + total; }
                    }
                    if (on_wake) { on_wake(); }
                },
                *task->ctrl, 30000);
        }

        if (dr.cancelled) {
            std::error_code ec;
            if (!extra_dest.empty()) { std::filesystem::remove(text::widen(extra_dest), ec); }
            if (is_archive_model) { std::filesystem::remove(text::widen(dest_path), ec); }
            {
                const std::lock_guard lock{mu_};
                task->snap.state = DownloadState::cancelled;
                task->snap.error = "Download cancelled";
            }
            log::warn("MODELS", "Download cancelled: {}", copy.name);
            if (on_finished) { on_finished(copy.id, false); }
            if (on_wake) { on_wake(); }
            return;
        }

        if (!dr.ok) {
            std::error_code ec;
            if (!extra_dest.empty()) { std::filesystem::remove(text::widen(extra_dest), ec); }
            std::string err_msg = dr.error.empty() ? "Download failed" : dr.error;
            {
                const std::lock_guard lock{mu_};
                task->snap.state = DownloadState::failed;
                task->snap.error = err_msg;
            }
            log::error("MODELS", "Download failed ({}): {}", copy.name, err_msg);
            if (on_finished) { on_finished(copy.id, false); }
            if (on_wake) { on_wake(); }
            return;
        }

        if (is_archive_model) {
            {
                const std::lock_guard lock{mu_};
                task->snap.state = DownloadState::extracting;
            }
            if (on_wake) { on_wake(); }

            std::error_code   ec;
            const std::string extract_dir = (copy.kind == ModelKind::llama_runtime)
                ? paths::llama_runtime_dir()
                : ((copy.kind == ModelKind::sherpa_runtime) ? paths::sherpa_runtime_dir()
                                                            : paths::join(paths::models_dir(), copy.id));
            std::filesystem::remove_all(text::widen(extract_dir), ec);
            std::string extract_err;
            bool        extracted = extract_archive(dest_path, extract_dir, &extract_err);
            if (extracted && !extra_dest.empty()) {
                extracted = extract_archive(extra_dest, extract_dir, &extract_err);
            }
            std::filesystem::remove(text::widen(dest_path), ec);
            if (!extra_dest.empty()) { std::filesystem::remove(text::widen(extra_dest), ec); }

            if (extracted && copy.id == "gptsovits-engine") {
                (void)paths::ensure_dir(paths::join(paths::models_dir(), "voices"));
            }

            if (extracted && copy.id == "fish-speech-engine") {
                const auto ext_root = std::filesystem::path{text::widen(extract_dir)};
                std::filesystem::path uv_exe;
                std::filesystem::path fs_root;
                for (const auto& entry : std::filesystem::recursive_directory_iterator(ext_root, ec)) {
                    if (!entry.is_regular_file(ec)) { continue; }
                    const std::string fn = text::to_lower_ascii(text::narrow(entry.path().filename().wstring()));
                    if (uv_exe.empty() && fn == "uv.exe") {
                        uv_exe = entry.path();
                    } else if (fs_root.empty() && fn == "api_server.py") {
                        const auto p1 = entry.path().parent_path();
                        if (text::to_lower_ascii(text::narrow(p1.filename().wstring())) == "tools") {
                            fs_root = p1.parent_path();
                        }
                    }
                }

                if (uv_exe.empty() || fs_root.empty()) {
                    extracted   = false;
                    extract_err = "Fish Speech archive missing uv.exe or tools/api_server.py";
                } else {
                    auto set_stage = [&](std::string msg) {
                        {
                            const std::lock_guard lock{mu_};
                            task->snap.status_detail = std::move(msg);
                        }
                        if (on_wake) { on_wake(); }
                    };

                    const auto sys         = probe_system_info();
                    const bool has_nv      = is_nvidia_gpu_name(sys.gpu_name);
                    const bool is_rtx50    = is_nvidia_blackwell_gpu(sys.gpu_name);
                    const wchar_t* torch_i = is_rtx50 ? L"https://download.pytorch.org/whl/cu128"
                                           : has_nv   ? L"https://download.pytorch.org/whl/cu124"
                                                      : L"https://download.pytorch.org/whl/cpu";
                    const auto venv_py = fs_root / L".venv" / L"Scripts" / L"python.exe";

                    set_stage("Creating isolated Python 3.12 runtime (1/4)...");
                    extracted = run_cancelable_setup_command(
                        uv_exe, L"venv --python 3.12 .venv", fs_root, *task->ctrl, extract_err);

                    if (extracted) {
                        set_stage(has_nv ? "Installing PyTorch CUDA runtime (2/4)..."
                                         : "Installing PyTorch CPU runtime (2/4)...");
                        extracted = run_cancelable_setup_command(
                            uv_exe,
                            std::format(L"pip install --python \"{}\" torch torchaudio --index-url {}",
                                        venv_py.wstring(), torch_i),
                            fs_root, *task->ctrl, extract_err);
                    }
                    if (extracted) {
                        set_stage("Installing Fish Speech dependencies (3/4)...");
                        extracted = run_cancelable_setup_command(
                            uv_exe,
                            std::format(L"pip install --python \"{}\" -e . huggingface_hub", venv_py.wstring()),
                            fs_root, *task->ctrl, extract_err);
                    }
                    if (extracted) {
                        set_stage("Downloading Fish Speech 1.5 weights (~1.5 GB) (4/4)...");
                        extracted = run_cancelable_setup_command(
                            venv_py,
                            L"-c \"from huggingface_hub import snapshot_download; "
                            L"snapshot_download('fishaudio/fish-speech-1.5', local_dir='checkpoints/fish-speech-1.5')\"",
                            fs_root, *task->ctrl, extract_err);
                    }
                    if (extracted) {
                        std::filesystem::create_directories(fs_root / L"references", ec);
                    }
                    if (task->ctrl->cancel.load(std::memory_order_acquire)) {
                        std::filesystem::remove_all(ext_root, ec);
                        {
                            const std::lock_guard lock{mu_};
                            task->snap.state = DownloadState::cancelled;
                            task->snap.error = "Setup cancelled";
                            task->snap.status_detail.clear();
                        }
                        if (on_finished) { on_finished(copy.id, false); }
                        if (on_wake) { on_wake(); }
                        return;
                    }
                }
            }

            if (extracted && (copy.kind == ModelKind::llama_runtime || copy.kind == ModelKind::sherpa_runtime)) {
                const std::string      vdir = (copy.kind == ModelKind::llama_runtime)
                    ? paths::llama_runtime_dir()
                    : paths::sherpa_runtime_dir();
                const std::string_view vtag = (copy.kind == ModelKind::llama_runtime)
                    ? std::string_view{copy.id}
                    : std::string_view{"full-tts"};
                FILE* vf = nullptr;
                _wfopen_s(&vf, text::widen(paths::join(vdir, "variant.txt")).c_str(), L"wb");
                if (vf != nullptr) {
                    std::fwrite(vtag.data(), 1, vtag.size(), vf);
                    std::fclose(vf);
                }
            }

            refresh_install_cache();
            if (!extracted || !is_installed(copy.id)) {
                const std::string detail = !extract_err.empty()
                    ? ("Failed to extract archive: " + extract_err)
                    : "Archive extracted, but expected model/runtime files were not found";
                {
                    const std::lock_guard lock{mu_};
                    task->snap.state = DownloadState::failed;
                    task->snap.error = detail;
                }
                log::error("MODELS", "Extraction failed for {}: {}", copy.name, detail);
                if (on_finished) { on_finished(copy.id, false); }
                if (on_wake) { on_wake(); }
                return;
            }
        }

        refresh_install_cache();
        {
            const std::lock_guard lock{mu_};
            task->snap.state = DownloadState::done;
            task->snap.error.clear();
        }
        log::info("MODELS", "Installed successfully: {}", copy.name);
        if (on_finished) { on_finished(copy.id, true); }
        if (on_wake) { on_wake(); }
    }};

    return true;
}

void ModelManager::cancel_download(std::string_view id)
{
    std::shared_ptr<CancelableDownload> ctrl;
    {
        const std::lock_guard lock{mu_};
        if (auto it = tasks_.find(std::string{id}); it != tasks_.end()) {
            ctrl = it->second->ctrl;
        }
    }
    if (ctrl) { ctrl->request_cancel(); }
}

void ModelManager::cancel_all_downloads()
{
    std::vector<std::shared_ptr<DownloadTask>> to_join;
    {
        const std::lock_guard lock{mu_};
        to_join.reserve(tasks_.size());
        for (auto& [id, task] : tasks_) {
            if (task->ctrl) { task->ctrl->request_cancel(); }
            to_join.push_back(task);
        }
    }
    for (auto& task : to_join) {
        if (task->worker.joinable()) { task->worker.join(); }
    }
    {
        const std::lock_guard lock{mu_};
        tasks_.clear();
    }
}

bool ModelManager::delete_installed(std::string_view id, std::string* err_out)
{
    const auto* e = find(id);
    if (!e) {
        if (err_out) { *err_out = "Unknown model id"; }
        return false;
    }

    std::shared_ptr<DownloadTask> done_task;
    {
        const std::lock_guard lock{mu_};
        if (auto it = tasks_.find(e->id); it != tasks_.end()) {
            const auto st = it->second->snap.state;
            if (st == DownloadState::downloading || st == DownloadState::extracting) {
                if (err_out) { *err_out = "Cancel active download before deleting"; }
                return false;
            }
            done_task = std::move(it->second);
            tasks_.erase(it);
        }
    }
    if (done_task && done_task->worker.joinable()) {
        done_task->worker.join();
    }

    std::error_code ec;
    if (e->kind == ModelKind::llama_runtime) {
        std::filesystem::remove_all(text::widen(paths::llama_runtime_dir()), ec);
    } else if (e->kind == ModelKind::sherpa_runtime) {
        std::filesystem::remove_all(text::widen(paths::sherpa_runtime_dir()), ec);
    } else if (e->kind == ModelKind::tts_server ||
               ((e->kind == ModelKind::whisper_asr || e->kind == ModelKind::tts_model) && is_archive_file(e->filename))) {
        std::filesystem::remove_all(text::widen(path_for(*e)), ec);
        std::filesystem::remove(text::widen(paths::join(paths::models_dir(), e->filename + ".tmp")), ec);
        std::filesystem::remove(text::widen(paths::join(paths::models_dir(), e->filename + ".tmp.meta")), ec);
    } else {
        const auto p = std::filesystem::path{text::widen(path_for(*e))};
        std::filesystem::remove(p, ec);
        std::filesystem::remove(text::widen(path_for(*e) + ".tmp"), ec);
        std::filesystem::remove(text::widen(path_for(*e) + ".tmp.meta"), ec);
        if (!e->extra_filename.empty()) {
            const std::string ep = paths::join(paths::models_dir(), e->extra_filename);
            std::error_code   ep_ec;
            std::filesystem::remove(text::widen(ep), ep_ec);
            std::filesystem::remove(text::widen(ep + ".tmp"), ep_ec);
            std::filesystem::remove(text::widen(ep + ".tmp.meta"), ep_ec);
        }
    }

    refresh_install_cache();
    if (ec) {
        if (err_out) { *err_out = ec.message(); }
        return false;
    }
    log::info("MODELS", "Deleted {}", e->name);
    return true;
}

ActiveDownloadSnapshot ModelManager::status_for(std::string_view id) const
{
    const std::lock_guard lock{mu_};
    if (auto it = tasks_.find(std::string{id}); it != tasks_.end()) {
        return it->second->snap;
    }
    ActiveDownloadSnapshot empty{};
    empty.entry_id = std::string{id};
    return empty;
}

std::vector<ActiveDownloadSnapshot> ModelManager::active_downloads() const
{
    std::vector<ActiveDownloadSnapshot> out;
    const std::lock_guard lock{mu_};
    for (const auto& [id, task] : tasks_) {
        if (task->snap.state == DownloadState::downloading || task->snap.state == DownloadState::extracting) {
            out.push_back(task->snap);
        }
    }
    return out;
}

ActiveDownloadSnapshot ModelManager::snapshot() const
{
    const std::lock_guard lock{mu_};
    for (const auto& [id, task] : tasks_) {
        if (task->snap.state == DownloadState::downloading || task->snap.state == DownloadState::extracting) {
            return task->snap;
        }
    }
    if (!tasks_.empty()) {
        return tasks_.begin()->second->snap;
    }
    return {};
}

} // namespace vrctt::core
