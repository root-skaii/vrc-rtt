# Speech & Local Models

Open **Models** (`Ctrl+3`) to download the files VRC-RTT needs to hear voices (and optionally translate offline). Everything downloads with one click, and you can cancel or delete any model anytime.

---

## What Are These 5 Sections? (Plain-English Guide)

If you're not into AI terms, here's all you need to know:

| Section | What it actually does | Do I need it? |
| :--- | :--- | :--- |
| **1. Voice Activity Detection (VAD)** | Tells the app *"someone is talking right now"* vs. keyboard clicks or silence. | **Yes** (tiny, under 1 MB). |
| **2. Speech-to-Text (S2T)** | Turns spoken voices (your mic & VRChat) into written text on your PC. | **Yes** (pick 1–2 models). |
| **3. Local Translation Models (GGUF)** | Translates written text **offline** on your own PC without internet. | **Optional** - skip if you use Google Translate or an online API. |
| **4. Local Voice / TTS Models (Sherpa-ONNX CPU)** | Speaks translations aloud locally with 0 VRAM usage (`Supertonic 3`, `Kokoro v1.1`, `Piper`, `Bronya`). | **Optional** - only needed if you want offline AI voice readback. |
| **5. Local Engine Runtimes (`llama-server` & `Sherpa-ONNX`)** | Helper runtimes powering Section 3 / `Qwen3-ASR` (`llama-server`) and Section 4 / TEN VAD / Sherpa S2T (`Sherpa-ONNX`). | **Only needed** for those local engines. |

> **What do labels like `Q5_0`, `Q8_0`, and `FP16` mean?**
> They're compression levels (kind of like MP3 vs. FLAC for audio):
> - **`Q5_0` / `Q4_K_M`**: Smaller download, lighter on your graphics card, great for most gaming PCs.
> - **`Q8_0`**: Slightly larger and a bit sharper.
> - **`FP16`**: Uncompressed full sizebest accuracy, but needs more graphics memory (VRAM).

---

## 1. Voice Activity Detection & Neural Audio

- **Silero VAD v6.2.0** (~864 KB) - **recommended default** neural VAD (`~24 ms` / `0.0035x RTF`, zero room-fan false positives, zero extra runtime).
- **TEN VAD (16 ms Low-Latency)** (~324 KB) - optional 16 ms-hop neural VAD (`~40 ms` / `0.0059x RTF`) for rapid speech-end cuts (raise threshold slightly on noisy mics; requires **Sherpa-ONNX** runtime in Section 5).
- **GTCRN Neural Speech Denoiser** (~523 KB) - optional offline neural mic denoiser (`~0.07x RTF`, single-threaded CPU) that strips mechanical keyboards, mouse clicks, and loud fan noise before Speech-to-Text (leave off in quiet rooms for minimum latency; requires **Sherpa-ONNX** runtime).

---

## 2. Speech-to-Text (S2T)

This is what hears your voice and VRChat players' voices. It runs **locally on your PC** (free, no internet needed).

- **My Mic vs. VRChat tabs**: You can use one all-around model for both, **or** assign a different specialist model to each side (for example, a Russian-tuned model for your mic and a Japanese or Chinese model for VRChat).
- **Recommended picks**:
  - Look for the **Recommended** badge or the "Recommended for ..." line right above the list-that's usually the best starting point for your language.
  - **Best for Russian, English & European languages**: `Parakeet TDT 0.6B v3 (Q8_0)` (fast Vulkan GPU, zero silence hallucinations) or `(Q4_K)` (blazing fast on pure CPU with 0 VRAM).
  - **Fast 0-VRAM CPU Japanese, Korean, Chinese & Russian (via Sherpa-ONNX)**: `GigaAM-v4 (RU+EN)` (`~311 ms`, `4.2%` err, zero silence hallucinations), `SenseVoiceSmall CJK+EN (ONNX INT8)` (`~234 ms`, matches Whisper Turbo GPU on Japanese & Korean), `Parakeet TDT-CTC 0.6B JA (ONNX INT8)`, or `Moonshine v2` (`EN`, `JA`, `ZH`, `KO`).
  - **Good all-rounders for Japanese & all 30+ languages**: `Whisper Large-v3-Turbo (Q8_0)` (`~155 ms` GPU with Dynamic Audio Context) or `(Q5_0)` - fast and works across all 30+ languages.
  - **Language specialists**: Dedicated models for Russian (`Podlodka`, `GigaAM-v4`), English (`Moonshine`, `Whisper EN`), German (`Whisper Turbo DE`), Japanese (`Parakeet JA`, `Moonshine JA`), Korean (`Moonshine KO`), and Chinese (`Moonshine ZH`, `Qwen3-ASR`). *(Note: `Kotoba-Whisper v2.0` was removed after benchmarks showed 77% error rate from phrase looping.)*
  - **Older PC / laptop without a dedicated graphics card**: Pick `Whisper Small (Q5_1)` or `Parakeet TDT 0.6B v3 (Q4_K)` (fast on CPU).
  - **`Qwen3-ASR (0.6B / 1.7B)`**: A newer multilingual voice recognizer that's especially accurate for Chinese, Korean, and Japanese. *(Requires downloading a `llama-server` runtime in Section 4.)*

---

## 3. Local Translation Models (GGUF) *(Optional)*

You only need this section if you want **100% offline translation** (with **Local Offline Translator** selected in the **Engines** tab).

- **Dedicated MT**: Models built specifically for translation (fast, small, stay on task-great defaults like `PLaMo 3 Translate 0.8B/2B` for Japanese pairs or `HY-MT3 1.8B / 7B / 30B-A3B MoE` for 102-language coverage).
- **Chat**: General-purpose local AI models (like `Gemma 4 E2B / E4B`, `Tiny Aya Global`, or `Qwen3.5 0.8B / 2B / 4B / 9B`) that also follow custom tone/style instructions.

---

## 4. Local Voice / TTS Models (`Sherpa-ONNX` CPU) *(Optional)*

Self-contained neural voice models that run inside VRC-RTT on your CPU with **zero GPU VRAM** and zero external voice dependencies (require **Sherpa-ONNX v2.0+** in Section 5, or 1-click **Auto-Setup Voice** in Settings):
- **`Supertonic 3 Multilingual (INT8)`** (~123 MB): All-in-one 44.1 kHz studio flow-matching TTS across **24+ languages** (`en, ja, ko, ru, ar, cs, da, de, el, es, fi, fr, hi, hu, id, it, nl, pl, pt, ro, sv, tr, uk, vi`) with 10 built-in voices (`F1..F5, M1..M5`) and sentence-level streaming (`~757 ms` avg TTFA at 4 threads, `0` clipping).
- **`Piper XiaoYa` / `Chaowen` (FP32 Clean, ~58 MB) & `VITS Bronya` (~115 MB)**: Ultra-fast Mandarin Chinese (`zh` / `zh-tw`) neural voices with built-in Chinese lexicons (`~64 ms` TTFA / `~289 ms` total, `0.07x RTF`, zero INT8 hiss).
- **`Kokoro v1.1` (FP32 Clean, ~348 MB, 103 voices)**: Studio-quality bilingual `zh+en` neural TTS with streaming chunks (`~1.0 s` TTFA at 4 threads; 3.3× faster than INT8 Kokoro on x86 CPUs).
- **`Meta MMS Thai (VITS)`** (~103 MB): Native offline Thai (`th`) neural TTS (`~608 ms`, character-level VITS) filling the Thai gap alongside Supertonic 3.

---

## 5. Local Engine Runtimes (`llama-server` & `Sherpa-ONNX`) *(Optional)*

- **`llama-server` (Vulkan / CUDA 12.4 / CUDA 13 / CPU)**: Needed for Section 3 offline GGUF translators or `Qwen3-ASR`. **Vulkan** (`~38 MB`) is the best default for almost every gaming PC (NVIDIA, AMD, Intel) and matches/beats CUDA 12.4 (`~766 MB`) on RTX 4060 in short VRChat sentences; **CUDA 13** targets modern RTX 40/50 drivers.
- **`Sherpa-ONNX` (~8.2 MB)**: Full ONNX runtime DLLs powering **local neural TTS (Section 4)**, **TEN VAD**, **GTCRN neural denoiser**, **GigaAM-v4 RU+EN**, **Parakeet JA**, **SenseVoiceSmall**, and **Moonshine v2**. *(Older `-no-tts` installs show an **Upgrade** button here.)*
