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

namespace vrctt::core {

namespace {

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
        // Prefer the lean `-no-tts-lib` bundle (~8 MB) containing just the C API + ONNX Runtime DLLs.
        if (auto u = resolve_github_asset_url("https://api.github.com/repos/k2-fsa/sherpa-onnx/releases/latest",
                                              "sherpa-onnx-", "win-x64-shared-MT-Release-no-tts-lib", ".tar.bz2");
            !u.empty()) {
            return u;
        }
        if (auto u = resolve_github_asset_url("https://api.github.com/repos/k2-fsa/sherpa-onnx/releases/latest",
                                              "sherpa-onnx-", "win-x64-shared-MT-Release-lib", ".tar.bz2");
            !u.empty()) {
            return u;
        }
        if (auto u = resolve_github_asset_url("https://api.github.com/repos/k2-fsa/sherpa-onnx/releases/latest",
                                              "sherpa-onnx-", "win-x64-shared-MT-Release", ".tar.bz2");
            !u.empty()) {
            return u;
        }
        return resolve_github_asset_url("https://api.github.com/repos/k2-fsa/sherpa-onnx/releases/latest",
                                        "sherpa-onnx-", "win-x64-shared-MD-Release-no-tts-lib", ".tar.bz2");
    }
    return std::string{token};
}

bool is_archive_file(std::string_view fn) noexcept
{
    return fn.ends_with(".tar.bz2") || fn.ends_with(".tar.gz") || fn.ends_with(".zip");
}

} // namespace

ModelManager::ModelManager()
{
    catalog_ = {
        {
            "silero-vad-v6",
            "Silero VAD v6.2.0",
            "REQUIRED (~864 KB)",
            "Fast neural Voice Activity Detection to prevent silence hallucinations (zero extra runtime).",
            ModelKind::silero_vad,
            "ggml-silero-v6.2.0.bin",
            "https://huggingface.co/ggml-org/whisper-vad/resolve/main/ggml-silero-v6.2.0.bin",
            {}, {},
            885098,
            true, true, true,
        },
        {
            "ten-vad",
            "TEN VAD (16 ms Low-Latency)",
            "FASTER VAD (~324 KB)",
            "Modern 16 ms neural VAD (~30-48% lower CPU & faster speech-end detection than Silero; requires Sherpa-ONNX runtime).",
            ModelKind::silero_vad,
            "ten-vad.onnx",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/ten-vad.onnx",
            {}, {},
            332211ULL,
            false, false, false,
        },
        {
            "gtcrn-denoiser",
            "GTCRN Neural Speech Denoiser",
            "NEURAL MIC (~523 KB)",
            "Optional ~48K-param neural denoiser (~0.09x RTF CPU) for loud keyboard/fan mics (requires Sherpa-ONNX runtime).",
            ModelKind::audio_enhancer,
            "gtcrn_simple.onnx",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/speech-enhancement-models/gtcrn_simple.onnx",
            {}, {},
            535638ULL,
            false, false, false,
        },
        {
            "kotoba-whisper-v2.0-f16",
            "Kotoba-Whisper v2.0 (FP16)",
            "BEST JA (~1.42 GB)",
            "Full-precision ReazonSpeech Japanese specialist; sharper JA phrasing than Q5_0 (~1.8 GB VRAM).",
            ModelKind::whisper_asr,
            "ggml-kotoba-whisper-v2.0.bin",
            "https://huggingface.co/kotoba-tech/kotoba-whisper-v2.0-ggml/resolve/main/ggml-kotoba-whisper-v2.0.bin",
            {}, {},
            1519521155ULL,
            false, false, false,
            "ja",
        },
        {
            "kotoba-whisper-v2.0-q5_0",
            "Kotoba-Whisper v2.0 (Q5_0)",
            "LIGHT JA (~513 MB)",
            "Distilled 2-layer ReazonSpeech JA model; fast on clean speech, may clip quiet VRChat endings.",
            ModelKind::whisper_asr,
            "ggml-kotoba-whisper-v2.0-q5_0.bin",
            "https://huggingface.co/kotoba-tech/kotoba-whisper-v2.0-ggml/resolve/main/ggml-kotoba-whisper-v2.0-q5_0.bin",
            {}, {},
            537819875ULL,
            false, false, false,
            "ja",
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
            "sherpa-gigaam-v3-ru",
            "GigaAM-v3 Russian Punctuated (ONNX INT8)",
            "PURE CPU RU (~162 MB)",
            "Sber Conformer RNN-T dedicated Russian ASR with punctuation (strictly Cyrillic, 0 VRAM CPU via Sherpa-ONNX).",
            ModelKind::whisper_asr,
            "sherpa-onnx-nemo-transducer-punct-giga-am-v3-russian-2025-12-16.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-nemo-transducer-punct-giga-am-v3-russian-2025-12-16.tar.bz2",
            {}, {},
            170197019ULL,
            false, false, false,
            "ru",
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
            "ULTRA-FAST CJK (~155 MB)",
            "Alibaba non-autoregressive ASR (JA/ZH/KO/EN, 0 VRAM CPU via Sherpa-ONNX); 10-17x faster than Whisper Small + BGM filtering.",
            ModelKind::whisper_asr,
            "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17.tar.bz2",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17.tar.bz2",
            {}, {},
            163002883ULL,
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
            "whisper-base-q5_1",
            "Whisper Base (Q5_1)",
            "ULTRA-LIGHT (~57 MB)",
            "Fastest emergency CPU fallback (~57 MB).",
            ModelKind::whisper_asr,
            "ggml-base-q5_1.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base-q5_1.bin",
            {}, {},
            59707625,
            false, false, false,
        },
        {
            "whisper-tiny-q5_1",
            "Whisper Tiny (Q5_1)",
            "INSTANT TEST (~31 MB)",
            "Smallest 31 MB multilingual Whisper for instant smoke tests or ultra-low-end CPUs.",
            ModelKind::whisper_asr,
            "ggml-tiny-q5_1.bin",
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-tiny-q5_1.bin",
            {}, {},
            32152673ULL,
            false, false, false,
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
            "MODERN AUDIO (~8 MB)",
            "Optional ONNX runtime DLLs enabling TEN VAD (16 ms), GTCRN neural denoiser, SenseVoiceSmall, Parakeet JA & Moonshine v2.",
            ModelKind::sherpa_runtime,
            "sherpa-onnx-win-x64-shared.tar.bz2",
            "github://k2-fsa/sherpa-onnx/win-x64-shared",
            {}, {},
            8307815ULL,
            false, false, false,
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
            "hymt-1.8b-q4",
            "HY-MT1.5 1.8B (Q4_K_M)",
            "LEGACY MT (~1.06 GB)",
            "Tencent 33-language translator (superseded by HY-MT3 1.8B).",
            ModelKind::local_llm_gguf,
            "HY-MT1.5-1.8B-Q4_K_M.gguf",
            "https://huggingface.co/tencent/HY-MT1.5-1.8B-GGUF/resolve/main/HY-MT1.5-1.8B-Q4_K_M.gguf",
            {}, {},
            1133080512ULL,
            false, false, false,
        },
        {
            "hymt-1.8b-q8",
            "HY-MT1.5 1.8B (Q8_0)",
            "SHARP TINY (~1.78 GB)",
            "8-bit quantized Tencent 1.8B dedicated translator; higher accuracy than Q4 while staying lightweight.",
            ModelKind::local_llm_gguf,
            "HY-MT1.5-1.8B-Q8_0.gguf",
            "https://huggingface.co/tencent/HY-MT1.5-1.8B-GGUF/resolve/main/HY-MT1.5-1.8B-Q8_0.gguf",
            {}, {},
            1908528288ULL,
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
            "translategemma-4b-q4",
            "TranslateGemma 4B IT (Q4_K_M)",
            "BEST 8GB LOCAL (~2.32 GB)",
            "Google dedicated 55-language translator; strong local quality sweet spot on 8 GB GPUs (~2.6 GB VRAM).",
            ModelKind::local_llm_gguf,
            "translategemma-4b-it.Q4_K_M.gguf",
            "https://huggingface.co/mradermacher/translategemma-4b-it-GGUF/resolve/main/translategemma-4b-it.Q4_K_M.gguf",
            {}, {},
            2489909760ULL,
            false, false, false,
        },
        {
            "gemma-3-4b-it-q4",
            "Gemma 3 4B IT (Q4_K_M)",
            "NATURAL TONE (~2.32 GB)",
            "Google Gemma 3 4B conversational model (140+ languages); natural spoken tone & context handling.",
            ModelKind::local_llm_gguf,
            "gemma-3-4b-it-Q4_K_M.gguf",
            "https://huggingface.co/unsloth/gemma-3-4b-it-GGUF/resolve/main/gemma-3-4b-it-Q4_K_M.gguf",
            {}, {},
            2489894016ULL,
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
            "qwen3-4b-instruct-q4",
            "Qwen3 4B Instruct 2507 (Q4_K_M)",
            "CONVERSATIONAL (~2.33 GB)",
            "Alibaba non-thinking 4B Instruct; strong casual slang, tone & context across languages (~2.8 GB VRAM).",
            ModelKind::local_llm_gguf,
            "Qwen3-4B-Instruct-2507-Q4_K_M.gguf",
            "https://huggingface.co/unsloth/Qwen3-4B-Instruct-2507-GGUF/resolve/main/Qwen3-4B-Instruct-2507-Q4_K_M.gguf",
            {}, {},
            2497281120ULL,
            false, false, false,
        },
        {
            "seed-x-ppo-7b-q4",
            "Seed-X PPO 7B (Q4_K_M)",
            "DEDICATED MT (~4.24 GB)",
            "ByteDance RL-tuned 28-language translation specialist; punchy natural phrasing for CJK/EU pairs.",
            ModelKind::local_llm_gguf,
            "Seed-X-PPO-7B.Q4_K_M.gguf",
            "https://huggingface.co/mradermacher/Seed-X-PPO-7B-GGUF/resolve/main/Seed-X-PPO-7B.Q4_K_M.gguf",
            {}, {},
            4557582848ULL,
            false, false, false,
        },
        {
            "hymt-7b-q4",
            "HY-MT1.5 7B (Q4_K_M)",
            "MAX MT (~4.31 GB)",
            "Tencent flagship 7B multilingual translator; top offline accuracy across 33+ languages (12+ GB VRAM or hybrid).",
            ModelKind::local_llm_gguf,
            "HY-MT1.5-7B-Q4_K_M.gguf",
            "https://huggingface.co/tencent/HY-MT1.5-7B-GGUF/resolve/main/HY-MT1.5-7B-Q4_K_M.gguf",
            {}, {},
            4624649312ULL,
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
            "tower-plus-9b-q4",
            "Unbabel Tower-Plus 9B (Q4_K_M)",
            "PRO MT (~5.37 GB)",
            "Unbabel open-source 9B dedicated translation model; excels at nuanced EU & Asian language pairs.",
            ModelKind::local_llm_gguf,
            "Tower-Plus-9B.Q4_K_M.gguf",
            "https://huggingface.co/mradermacher/Tower-Plus-9B-GGUF/resolve/main/Tower-Plus-9B.Q4_K_M.gguf",
            {}, {},
            5761058336ULL,
            false, false, false,
        },
        {
            "translategemma-12b-q4",
            "TranslateGemma 12B IT (Q4_K_M)",
            "ULTRA 12B (~6.80 GB)",
            "Google flagship 12B dedicated 55-language translator; maximum offline quality (12+ GB VRAM or hybrid).",
            ModelKind::local_llm_gguf,
            "translategemma-12b-it.Q4_K_M.gguf",
            "https://huggingface.co/mradermacher/translategemma-12b-it-GGUF/resolve/main/translategemma-12b-it.Q4_K_M.gguf",
            {}, {},
            7300794112ULL,
            false, false, false,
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
    if (e.kind == ModelKind::whisper_asr && is_archive_file(e.filename)) {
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

std::string ModelManager::sherpa_dll_path() const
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

ModelManager::CachedInstallInfo ModelManager::probe_install_uncached(const ModelCatalogEntry& e) const
{
    CachedInstallInfo info{};
    std::error_code   ec;
    if (e.kind == ModelKind::sherpa_runtime) {
        const std::string dll = sherpa_dll_path();
        if (dll.empty()) { return info; }
        info.installed = true;
        const auto dir = std::filesystem::path{text::widen(paths::sherpa_runtime_dir())};
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec)) { info.size_bytes += entry.file_size(ec); }
        }
        return info;
    }
    if (e.kind == ModelKind::whisper_asr && is_archive_file(e.filename)) {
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
    std::unordered_map<std::string, CachedInstallInfo> fresh;
    fresh.reserve(catalog_.size());
    for (const auto& e : catalog_) {
        fresh.emplace(e.id, probe_install_uncached(e));
    }
    const std::lock_guard lock{mu_};
    install_cache_ = std::move(fresh);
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
                                       (copy.kind == ModelKind::whisper_asr && is_archive_file(copy.filename)));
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

            if (extracted && copy.kind == ModelKind::llama_runtime) {
                FILE* vf = nullptr;
                _wfopen_s(&vf, text::widen(paths::join(paths::llama_runtime_dir(), "variant.txt")).c_str(), L"wb");
                if (vf != nullptr) {
                    std::fwrite(copy.id.data(), 1, copy.id.size(), vf);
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
    } else if (e->kind == ModelKind::whisper_asr && is_archive_file(e->filename)) {
        std::filesystem::remove_all(text::widen(path_for(*e)), ec);
        std::filesystem::remove(text::widen(paths::join(paths::models_dir(), e->filename + ".tmp")), ec);
    } else {
        const auto p = std::filesystem::path{text::widen(path_for(*e))};
        std::filesystem::remove(p, ec);
        std::filesystem::remove(text::widen(path_for(*e) + ".tmp"), ec);
        if (!e->extra_filename.empty()) {
            const std::string ep = paths::join(paths::models_dir(), e->extra_filename);
            std::error_code   ep_ec;
            std::filesystem::remove(text::widen(ep), ep_ec);
            std::filesystem::remove(text::widen(ep + ".tmp"), ep_ec);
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
